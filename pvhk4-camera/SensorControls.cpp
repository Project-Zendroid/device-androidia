/*
 * Copyright (C) 2026 The Zendroid Project
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include "SensorControls.h"

#include <linux/media-bus-format.h>
#include <linux/v4l2-subdev.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <log/log.h>

#include "MediaGraph.h"

namespace pvhk4 {
namespace {

std::string ErrnoString(const char* what) {
    return std::string(what) + ": " + strerror(errno) + " (" + std::to_string(errno) + ")";
}

int32_t ClampToInt(int64_t v) {
    return static_cast<int32_t>(std::clamp<int64_t>(v, INT32_MIN, INT32_MAX));
}

}  // namespace

int32_t SensorControls::alignValue(int32_t value, const V4l2ControlRange& range) const {
    if (!range.valid) {
        return value;
    }
    value = std::clamp(value, range.min, range.max);
    if (range.step > 1) {
        const int32_t offset = value - range.min;
        const int32_t aligned = range.min + (offset / range.step) * range.step;
        const int32_t upper = std::min(range.max, aligned + range.step);
        if (upper - aligned <= value - aligned) {
            return upper;
        }
        return aligned;
    }
    return value;
}

bool SensorControls::queryRange(int fd, uint32_t id, V4l2ControlRange* range,
                                std::string* error) const {
    if (range == nullptr) {
        if (error != nullptr) {
            *error = "null control range";
        }
        return false;
    }
    v4l2_queryctrl q{};
    q.id = id;
    if (::ioctl(fd, VIDIOC_QUERYCTRL, &q) < 0) {
        if (error != nullptr) {
            *error = ErrnoString("VIDIOC_QUERYCTRL");
        }
        return false;
    }
    if (q.flags & V4L2_CTRL_FLAG_DISABLED) {
        if (error != nullptr) {
            *error = "V4L2 control is disabled";
        }
        return false;
    }
    range->valid = true;
    range->min = q.minimum;
    range->max = q.maximum;
    range->step = std::max(1, q.step);
    range->defaultValue = q.default_value;
    return true;
}

bool SensorControls::readControl(int fd, uint32_t id, int32_t* value, std::string* error) const {
    if (value == nullptr) {
        if (error != nullptr) {
            *error = "null control value";
        }
        return false;
    }
    v4l2_control c{};
    c.id = id;
    if (::ioctl(fd, VIDIOC_G_CTRL, &c) < 0) {
        if (error != nullptr) {
            *error = ErrnoString("VIDIOC_G_CTRL");
        }
        return false;
    }
    *value = c.value;
    return true;
}

bool SensorControls::writeControl(int fd, uint32_t id, int32_t value, std::string* error) const {
    v4l2_control c{};
    c.id = id;
    c.value = value;
    if (::ioctl(fd, VIDIOC_S_CTRL, &c) < 0) {
        if (error != nullptr) {
            *error = ErrnoString("VIDIOC_S_CTRL");
        }
        return false;
    }
    int32_t readback = 0;
    if (!readControl(fd, id, &readback, error)) {
        return false;
    }
    if (readback != value) {
        if (error != nullptr) {
            *error = "V4L2 control readback mismatch for id " + std::to_string(id) +
                     ": wanted " + std::to_string(value) + ", got " + std::to_string(readback);
        }
        return false;
    }
    return true;
}

bool SensorControls::configure(int sensorFd, const SensorProfile& profile, const SensorMode& mode,
                               std::string* error) {
    reset();
    if (sensorFd < 0) {
        if (error != nullptr) {
            *error = "invalid sensor fd";
        }
        return false;
    }
    sensorFd_ = sensorFd;
    width_ = mode.width;
    height_ = mode.height;
    exposureMargin_ = std::max(0, mode.exposureMargin);
    exposureShift_ = std::max(0, mode.exposureShift);

    uint32_t code = 0;
    if (!MediaGraph::setSubdevFormat(sensorFd_, 0, width_, height_, &code, error)) {
        return false;
    }
    if (code != MEDIA_BUS_FMT_SGRBG10_1X10) {
        if (error != nullptr) {
            *error = "sensor bus format is not SGRBG10 (got 0x" + std::to_string(code) + ")";
        }
        return false;
    }

    V4l2ControlRange vblankRange{};
    if (!queryRange(sensorFd_, V4L2_CID_VBLANK, &vblankRange, error)) {
        return false;
    }
    vblank_ = alignValue(vblankRange.defaultValue, vblankRange);
    if (!writeControl(sensorFd_, V4L2_CID_VBLANK, vblank_, error)) {
        return false;
    }

    // Explicitly disable the sensor test pattern; all capture is real pixels.
    V4l2ControlRange testPattern{};
    std::string testPatternError;
    if (queryRange(sensorFd_, V4L2_CID_TEST_PATTERN, &testPattern, &testPatternError)) {
        const int32_t value = alignValue(0, testPattern);
        if (!writeControl(sensorFd_, V4L2_CID_TEST_PATTERN, value, error)) {
            return false;
        }
    } else {
        ALOGW("pvhk4.camera: sensor has no test-pattern control: %s", testPatternError.c_str());
    }

    // The rear driver updates the exposure range when VBLANK/mode changes, so
    // always query the exposure range after both operations.
    if (!queryRange(sensorFd_, V4L2_CID_EXPOSURE, &exposureRange_, error) ||
        !queryRange(sensorFd_, V4L2_CID_ANALOGUE_GAIN, &analogGainRange_, error) ||
        !queryRange(sensorFd_, V4L2_CID_DIGITAL_GAIN, &digitalGainRange_, error)) {
        return false;
    }

    // OV08X40 full mode has exposure_shift=1 in the kernel driver and the
    // driver recomputes the exposure range after VBLANK with an extra shift.
    // The physically meaningful upper bound in HAL control units is the frame
    // length minus the mode's exposure margin; clamp it here so reported
    // exposure times and AE limits stay inside one frame period.
    if (exposureRange_.valid) {
        const int32_t frameLines = height_ + std::max(0, vblank_);
        const int32_t physicalMax = std::max(exposureRange_.min,
                                             frameLines - exposureMargin_);
        exposureRange_.max = std::min(exposureRange_.max, physicalMax);
        exposureRange_.defaultValue =
                std::clamp(exposureRange_.defaultValue, exposureRange_.min, exposureRange_.max);
    }
    vblankRange_ = vblankRange;
    vblank_ = alignValue(vblankRange_.defaultValue, vblankRange_);
    exposure_ = alignValue(mode.defaultExposure, exposureRange_);
    analogGain_ = alignValue(mode.defaultAnalogGain, analogGainRange_);
    digitalGain_ = alignValue(mode.defaultDigitalGain, digitalGainRange_);

    if (!writeControl(sensorFd_, V4L2_CID_EXPOSURE, exposure_, error) ||
        !writeControl(sensorFd_, V4L2_CID_ANALOGUE_GAIN, analogGain_, error) ||
        !writeControl(sensorFd_, V4L2_CID_DIGITAL_GAIN, digitalGain_, error)) {
        return false;
    }

    // Default frame duration from the measured 30 fps cadence. Using the
    // reported default vblank keeps the line-time estimate valid regardless of
    // whether the driver exposes the binned mode's reduced VTS.
    const int64_t totalLines = static_cast<int64_t>(height_) + std::max(0, vblank_);
    lineTimeNs_ = std::max<int64_t>(1, mode.nominalFrameDurationNs / std::max<int64_t>(1, totalLines));
    ALOGI("pvhk4.camera: %s %ux%u vblank=%d exposure=%d[%d..%d] gain=%d[%d..%d] digital=%d[%d..%d] line=%lldns",
          profile.displayName, width_, height_, vblank_, exposure_, exposureRange_.min,
          exposureRange_.max, analogGain_, analogGainRange_.min, analogGainRange_.max, digitalGain_,
          digitalGainRange_.min, digitalGainRange_.max, static_cast<long long>(lineTimeNs_));
    return true;
}

void SensorControls::reset() {
    sensorFd_ = -1;
    width_ = 0;
    height_ = 0;
    vblank_ = 0;
    exposureMargin_ = 0;
    exposureShift_ = 0;
    exposure_ = 0;
    analogGain_ = 0;
    digitalGain_ = 0;
    lineTimeNs_ = 0;
    exposureRange_ = V4l2ControlRange{};
    analogGainRange_ = V4l2ControlRange{};
    digitalGainRange_ = V4l2ControlRange{};
    vblankRange_ = V4l2ControlRange{};
}

bool SensorControls::setExposure(int32_t lines, std::string* error) {
    if (!exposureRange_.valid) {
        if (error != nullptr) {
            *error = "exposure control is not initialized";
        }
        return false;
    }
    const int32_t value = alignValue(lines, exposureRange_);
    if (!writeControl(sensorFd_, V4L2_CID_EXPOSURE, value, error)) {
        return false;
    }
    exposure_ = value;
    return true;
}

bool SensorControls::setAnalogGain(int32_t gain, std::string* error) {
    if (!analogGainRange_.valid) {
        if (error != nullptr) {
            *error = "analog gain control is not initialized";
        }
        return false;
    }
    const int32_t value = alignValue(gain, analogGainRange_);
    if (!writeControl(sensorFd_, V4L2_CID_ANALOGUE_GAIN, value, error)) {
        return false;
    }
    analogGain_ = value;
    return true;
}

bool SensorControls::setDigitalGain(int32_t gain, std::string* error) {
    if (!digitalGainRange_.valid) {
        if (error != nullptr) {
            *error = "digital gain control is not initialized";
        }
        return false;
    }
    const int32_t value = alignValue(gain, digitalGainRange_);
    if (!writeControl(sensorFd_, V4L2_CID_DIGITAL_GAIN, value, error)) {
        return false;
    }
    digitalGain_ = value;
    return true;
}

bool SensorControls::setFrameDurationNs(int64_t durationNs, std::string* error) {
    if (!vblankRange_.valid || lineTimeNs_ <= 0) {
        if (error != nullptr) {
            *error = "vblank control is not initialized";
        }
        return false;
    }
    const int64_t totalLines = std::max<int64_t>(
            static_cast<int64_t>(height_), (durationNs + lineTimeNs_ / 2) / lineTimeNs_);
    const int32_t targetVblank = alignValue(
            ClampToInt(totalLines - height_), vblankRange_);
    if (targetVblank != vblank_) {
        if (!writeControl(sensorFd_, V4L2_CID_VBLANK, targetVblank, error)) {
            return false;
        }
        vblank_ = targetVblank;
        V4l2ControlRange refreshed;
        if (!queryRange(sensorFd_, V4L2_CID_EXPOSURE, &refreshed, error)) {
            return false;
        }
        exposureRange_ = refreshed;
        if (exposureRange_.valid) {
            const int32_t frameLines = height_ + std::max(0, vblank_);
            const int32_t physicalMax = std::max(exposureRange_.min,
                                                 frameLines - exposureMargin_);
            exposureRange_.max = std::min(exposureRange_.max, physicalMax);
        }
        if (exposure_ > exposureRange_.max) {
            const int32_t clamped = alignValue(exposureRange_.max, exposureRange_);
            if (!writeControl(sensorFd_, V4L2_CID_EXPOSURE, clamped, error)) {
                return false;
            }
            exposure_ = clamped;
        }
    }
    return true;
}

int64_t SensorControls::frameDurationNs() const {
    return lineTimeNs_ * (static_cast<int64_t>(height_) + std::max(0, vblank_));
}

int64_t SensorControls::exposureTimeNs(int32_t lines) const {
    return lineTimeNs_ * std::max<int32_t>(0, lines);
}

int64_t SensorControls::rollingShutterSkewNs() const {
    if (lineTimeNs_ <= 0 || height_ <= 0) {
        return 0;
    }
    // For shifted modes (OV08X40 full) lineTimeNs_ is expressed in control
    // units (two physical lines per unit), while rolling-shutter readout is
    // height physical lines.
    const int64_t divisor = int64_t{1} << std::min(4, exposureShift_);
    return std::max<int64_t>(1, lineTimeNs_ * height_ / divisor);
}

int32_t SensorControls::isoFromGains(int32_t analogGain, int32_t digitalGain) const {
    const double gain =
            (static_cast<double>(std::max(0, analogGain)) / kDefaultIsoCode) *
            (static_cast<double>(std::max(1, digitalGain)) / kDefaultDigitalGainCode);
    return static_cast<int32_t>(kBaseIso * gain + 0.5);
}

int32_t SensorControls::maxIso() const {
    return isoFromGains(analogGainRange_.valid ? analogGainRange_.max : kDefaultIsoCode,
                        kDefaultDigitalGainCode);
}

int64_t SensorControls::maxExposureTimeNs() const {
    return exposureTimeNs(exposureRange_.valid ? exposureRange_.max : 0);
}

}  // namespace pvhk4
