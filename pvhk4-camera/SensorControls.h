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

#pragma once

#include <cstdint>
#include <string>

#include "SensorProfiles.h"

namespace pvhk4 {

struct V4l2ControlRange {
    bool valid = false;
    int32_t min = 0;
    int32_t max = 0;
    int32_t step = 1;
    int32_t defaultValue = 0;
};

// Programs the sensor subdev through standard V4L2 controls. The HAL always
// talks in driver control units (lines / gain codes) and keeps readback values;
// conversion to Android exposure time and ISO lives in one place here.
class SensorControls {
  public:
    SensorControls() = default;

    bool configure(int sensorFd, const SensorProfile& profile, const SensorMode& mode,
                   std::string* error);

    void reset();

    bool setExposure(int32_t lines, std::string* error);
    bool setAnalogGain(int32_t gain, std::string* error);
    bool setDigitalGain(int32_t gain, std::string* error);
    bool setFrameDurationNs(int64_t durationNs, std::string* error);

    int32_t exposureLines() const { return exposure_; }
    int32_t analogGain() const { return analogGain_; }
    int32_t digitalGain() const { return digitalGain_; }
    int32_t vblank() const { return vblank_; }
    int32_t height() const { return height_; }
    int64_t lineTimeNs() const { return lineTimeNs_; }
    int64_t frameDurationNs() const;
    int64_t exposureTimeNs(int32_t lines) const;
    int64_t rollingShutterSkewNs() const;
    int32_t isoFromGains(int32_t analogGain, int32_t digitalGain) const;

    V4l2ControlRange exposureRange() const { return exposureRange_; }
    V4l2ControlRange analogGainRange() const { return analogGainRange_; }
    V4l2ControlRange digitalGainRange() const { return digitalGainRange_; }
    V4l2ControlRange vblankRange() const { return vblankRange_; }

    int32_t maxAnalogGain() const { return analogGainRange_.max; }
    int32_t maxIso() const;
    int64_t maxExposureTimeNs() const;

  private:
    bool queryRange(int fd, uint32_t id, V4l2ControlRange* range, std::string* error) const;
    bool readControl(int fd, uint32_t id, int32_t* value, std::string* error) const;
    bool writeControl(int fd, uint32_t id, int32_t value, std::string* error) const;
    int32_t alignValue(int32_t value, const V4l2ControlRange& range) const;

    int sensorFd_ = -1;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    int32_t exposureMargin_ = 0;
    int32_t exposureShift_ = 0;
    int32_t vblank_ = 0;
    int32_t exposure_ = 0;
    int32_t analogGain_ = 0;
    int32_t digitalGain_ = 0;
    int64_t lineTimeNs_ = 0;
    V4l2ControlRange exposureRange_{};
    V4l2ControlRange analogGainRange_{};
    V4l2ControlRange digitalGainRange_{};
    V4l2ControlRange vblankRange_{};
};

}  // namespace pvhk4
