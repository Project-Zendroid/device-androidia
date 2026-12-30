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

// B1/B2 hardware smoke test. Run as root on pvhk4 after loading the camera
// modules. It deliberately uses the same MediaGraph/Ipu6Capture/RawIsp/
// DirectPipeline/JpegWriter classes as the HAL service.

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <system/graphics-base-v1.0.h>
#include <string>
#include <sys/stat.h>

#include <linux/videodev2.h>

#include <aidl/android/hardware/camera/device/RequestTemplate.h>
#include <aidl/android/hardware/camera/device/Stream.h>
#include <aidl/android/hardware/camera/device/StreamConfigurationMode.h>
#include <aidl/android/hardware/camera/device/StreamRotation.h>
#include <aidl/android/hardware/camera/device/StreamType.h>
#include <system/camera_metadata.h>
#include <vector>

#include <libyuv/convert.h>
#include <libyuv/convert_argb.h>
#include "AutoControl.h"
#include "CameraPipeline.h"
#include "Characteristics.h"
#include "DirectPipeline.h"
#include "Ipu6Capture.h"
#include "JpegWriter.h"
#include "MediaGraph.h"
#include "RawIsp.h"
#include "SensorProfiles.h"
#include "StreamPlan.h"
#include "YuvWriter.h"

namespace pvhk4 {
namespace {

bool WriteFile(const std::string& path, const void* data, size_t size) {
    FILE* f = fopen(path.c_str(), "wb");
    if (f == nullptr) {
        printf("FAIL: cannot open %s: %s\n", path.c_str(), strerror(errno));
        return false;
    }
    const bool ok = fwrite(data, 1, size, f) == size;
    fclose(f);
    if (!ok) {
        printf("FAIL: short write %s\n", path.c_str());
    }
    return ok;
}

bool WritePpm(const std::string& path, const I420Image& image) {
    if (!image.valid()) {
        return false;
    }
    std::vector<uint8_t> rgb(static_cast<size_t>(image.width) * image.height * 3);
    if (libyuv::I420ToRAW(image.y.data(), static_cast<int>(image.strideY), image.u.data(),
                          static_cast<int>(image.strideU), image.v.data(),
                          static_cast<int>(image.strideV), rgb.data(),
                          static_cast<int>(image.width * 3), static_cast<int>(image.width),
                          static_cast<int>(image.height)) != 0) {
        return false;
    }
    FILE* f = fopen(path.c_str(), "wb");
    if (f == nullptr) {
        printf("FAIL: cannot open %s: %s\n", path.c_str(), strerror(errno));
        return false;
    }
    fprintf(f, "P6\n%u %u\n255\n", image.width, image.height);
    const bool ok = fwrite(rgb.data(), 1, rgb.size(), f) == rgb.size();
    fclose(f);
    return ok;
}

double MeanY(const I420Image& image) {
    if (!image.valid()) {
        return 0.0;
    }
    uint64_t sum = 0;
    for (uint32_t y = 0; y < image.height; ++y) {
        const uint8_t* row = image.y.data() + static_cast<size_t>(y) * image.strideY;
        for (uint32_t x = 0; x < image.width; ++x) {
            sum += row[x];
        }
    }
    return static_cast<double>(sum) / (static_cast<double>(image.width) * image.height);
}

int RunProbe() {
    int failures = 0;
    for (const SensorProfile* profile : kSensors) {
        std::string error;
        if (MediaGraph::probe(*profile, &error)) {
            printf("PASS probe %s (%s)\n", profile->displayName, profile->entityPrefix);
        } else {
            printf("FAIL probe %s: %s\n", profile->displayName, error.c_str());
            ++failures;
        }
    }
    return failures == 0 ? 0 : 1;
}

int RunB1(const SensorProfile& profile, int modeIndex, int frames, const std::string& outDir) {
    Ipu6Capture capture;
    RawIsp isp;
    std::string error;
    if (!capture.configure(profile, profile.modes[modeIndex], &error)) {
        printf("FAIL b1 configure %s: %s\n", profile.displayName, error.c_str());
        return 1;
    }
    if (!capture.start(&error)) {
        printf("FAIL b1 start %s: %s\n", profile.displayName, error.c_str());
        capture.stop();
        return 1;
    }

    const auto start = std::chrono::steady_clock::now();
    uint32_t lastSequence = 0;
    int received = 0;
    std::vector<uint8_t> lastRaw;
    I420Image lastPreview;
    for (int i = 0; i < frames; ++i) {
        Ipu6Capture::DequeuedRaw raw;
        const auto status = capture.dequeue(-1, 3000, &raw, &error);
        if (status != Ipu6Capture::DequeueStatus::kOk) {
            printf("FAIL b1 dequeue %s frame %d: %s\n", profile.displayName, i, error.c_str());
            capture.stop();
            return 1;
        }
        ++received;
        lastSequence = raw.view().sequence;
        RawStats stats;
        if (!isp.analyze(raw.view(), profile.blackLevel, profile.whiteLevel, &stats, &error)) {
            printf("FAIL b1 analyze %s: %s\n", profile.displayName, error.c_str());
            raw.release();
            capture.stop();
            return 1;
        }
        if (i == 0 || i == frames - 1) {
            printf("B1 %s frame=%d seq=%u bytes=%zu stride=%u ts=%lld meanGAll=%.2f p50=%d p90=%d sat=%llu\n",
                   profile.displayName, i, raw.view().sequence, raw.view().bytesUsed,
                   raw.view().stride, static_cast<long long>(raw.view().timestampNs), stats.meanGAll,
                   stats.p50G, stats.p90G,
                   static_cast<unsigned long long>(stats.saturatedSamples));
        }
        if (i == frames - 1 && !outDir.empty()) {
            lastRaw.assign(raw.view().data, raw.view().data + raw.view().bytesUsed);
            IspParams params;
            params.blackLevel = profile.blackLevel;
            params.whiteLevel = profile.whiteLevel;
            I420Image full;
            if (!isp.render(raw.view(), params, &full, &error) ||
                !YuvWriter::cropScaleI420(full, profile.pixelArrayWidth, profile.pixelArrayHeight,
                                          0, 0, profile.pixelArrayWidth,
                                          profile.pixelArrayHeight, 640, 480, &lastPreview,
                                          &error)) {
                printf("FAIL b1 render %s: %s\n", profile.displayName, error.c_str());
                raw.release();
                capture.stop();
                return 1;
            }
        }
        if (!raw.release(&error)) {
            printf("FAIL b1 requeue %s: %s\n", profile.displayName, error.c_str());
            capture.stop();
            return 1;
        }
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now() - start)
                                 .count();
    printf("PASS b1 %s frames=%d last_seq=%u elapsed_ms=%lld fps=%.2f\n", profile.displayName,
           received, lastSequence, static_cast<long long>(elapsed),
           elapsed > 0 ? received * 1000.0 / elapsed : 0.0);
    if (!outDir.empty()) {
        const std::string stem =
                outDir + "/b1-" + profile.id + (modeIndex == 0 ? "-small" : "-full");
        WriteFile(stem + ".raw", lastRaw.data(), lastRaw.size());
        WritePpm(stem + ".ppm", lastPreview);
    }
    capture.stop();
    return 0;
}

int RunStepTest(const SensorProfile& profile, int modeIndex = 0) {
    Ipu6Capture capture;
    RawIsp isp;
    std::string error;
    if (!capture.configure(profile, profile.modes[modeIndex], &error) ||
        !capture.start(&error)) {
        printf("FAIL step configure/start %s: %s\n", profile.displayName, error.c_str());
        capture.stop();
        return 1;
    }
    capture.applySensorControls(100, 128, 1024, &error);
    // Let startup/exposure settle.
    for (int i = 0; i < 12; ++i) {
        Ipu6Capture::DequeuedRaw raw;
        auto st = capture.dequeue(-1, 3000, &raw, &error);
        if (st != Ipu6Capture::DequeueStatus::kOk) {
            printf("FAIL step settle %s: %s\n", profile.displayName, error.c_str());
            capture.stop();
            return 1;
        }
        raw.release();
    }
    // Wait for any buffers already exposed with the old setting.
    capture.requestDrain();
    uint32_t changeSeq = 0;
    const int32_t highExposure = profile.frontFacing ? 1500 : 1000;
    for (int i = 0; i < 20; ++i) {
        Ipu6Capture::DequeuedRaw raw;
        auto st = capture.dequeue(-1, 3000, &raw, &error);
        if (st != Ipu6Capture::DequeueStatus::kOk) {
            printf("FAIL step capture %s: %s\n", profile.displayName, error.c_str());
            capture.stop();
            return 1;
        }
        RawStats stats;
        isp.analyze(raw.view(), profile.blackLevel, profile.whiteLevel, &stats, &error);
        printf("CB seq=%u mean=%d exp=%d\n", raw.view().sequence, static_cast<int>(stats.meanGAll), capture.sensor().exposureLines());
        if (i == 2) {
            changeSeq = raw.view().sequence;
            capture.applySensorControls(highExposure, 512, 1024, &error);
            printf("STEP %s: applied exposure=%d gain=512 after seq=%u\n",
                   profile.displayName, highExposure, changeSeq);
        }
        raw.release();
    }
    capture.stop();
    return 0;
}

int RunSweep(const SensorProfile& profile) {
    Ipu6Capture capture;
    RawIsp isp;
    std::string error;
    if (!capture.configure(profile, profile.modes[0], &error) ||
        !capture.start(&error)) {
        printf("FAIL sweep configure/start %s: %s\n", profile.displayName, error.c_str());
        capture.stop();
        return 1;
    }
    const int32_t exposures[] = {6, 50, 100, 260, 500, 800, 1200, 1800, 2600, 3500, 4400};
    for (const int32_t exposure : exposures) {
        capture.applySensorControls(exposure, 128, 1024, &error);
        Ipu6Capture::DequeuedRaw last;
        RawStats stats;
        uint32_t seq = 0;
        for (int i = 0; i < 5; ++i) {
            Ipu6Capture::DequeuedRaw raw;
            auto st = capture.dequeue(-1, 3000, &raw, &error);
            if (st != Ipu6Capture::DequeueStatus::kOk) {
                printf("FAIL sweep %s: %s\n", profile.displayName, error.c_str());
                capture.stop();
                return 1;
            }
            seq = raw.view().sequence;
            isp.analyze(raw.view(), profile.blackLevel, profile.whiteLevel, &stats, &error);
            raw.release();
        }
        printf("SWEEP %s exposure=%d seq=%u meanGAll=%.2f p50=%d p90=%d sat=%llu\n",
               profile.displayName, exposure, seq, stats.meanGAll, stats.p50G, stats.p90G,
               static_cast<unsigned long long>(stats.saturatedSamples));
    }
    capture.stop();
    return 0;
}

int RunB2(const SensorProfile& profile, int frames, const std::string& outDir,
          int modeIndex = 0) {
    StreamPlan plan;
    plan.profile = &profile;
    plan.mode = &profile.modes[modeIndex];
    plan.modeIndex = static_cast<uint32_t>(modeIndex);
    plan.color = StreamColorConfig{false, false, true};
    StreamSpec yuv;
    yuv.id = 0;
    yuv.width = 640;
    yuv.height = 480;
    yuv.requestedFormat = PixelFormat::YCBCR_420_888;
    yuv.overrideFormat = PixelFormat::YCBCR_420_888;
    yuv.maxBuffers = 3;
    yuv.isYuv = true;
    plan.streams.push_back(yuv);
    StreamSpec blob;
    blob.id = 1;
    blob.width = 640;
    blob.height = 480;
    blob.requestedFormat = PixelFormat::BLOB;
    blob.overrideFormat = PixelFormat::BLOB;
    blob.dataSpace = Dataspace::JFIF;
    blob.bufferSize = 4 * 1024 * 1024;
    blob.maxBuffers = 3;
    blob.isBlob = true;
    plan.streams.push_back(blob);

    DirectPipeline pipeline;
    std::string error;
    if (pipeline.configure(profile, plan, &error) != Status::OK) {
        printf("FAIL b2 configure %s: %s\n", profile.displayName, error.c_str());
        return 1;
    }

    Frame lastFrame;
    lastFrame.timestampNs = 0;
    int received = 0;
    const auto pipelineStart = std::chrono::steady_clock::now();
    for (int i = 0; i < frames; ++i) {
        ControlInputs inputs;
        inputs.jpegQuality = 90;
        inputs.jpegThumbnailQuality = 80;
        inputs.jpegThumbnailWidth = 160;
        inputs.jpegThumbnailHeight = 120;
        inputs.hasRequestId = true;
        inputs.requestId = i;
        Frame frame;
        const PipelineResult result = pipeline.next(inputs, -1, &frame, &error);
        if (result != PipelineResult::kOk) {
            printf("FAIL b2 next %s frame %d: %s\n", profile.displayName, i, error.c_str());
            pipeline.stop();
            return 1;
        }
        ++received;
        if (i == 0 || i == frames - 1 || i % 10 == 0) {
            printf("B2 %s frame=%d seq=%u exp=%lldns iso=%d gains=%.2f/%.2f ae=%u awb=%u meanY=%.2f\n",
                   profile.displayName, i, frame.sequence,
                   static_cast<long long>(frame.controls.exposureTimeNs),
                   frame.controls.sensitivityIso, frame.controls.gainR, frame.controls.gainB,
                   frame.controls.aeState, frame.controls.awbState, MeanY(frame.image));
        }
        if (i == frames - 1) {
            lastFrame = std::move(frame);
        }
    }

    const auto pipelineElapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                           std::chrono::steady_clock::now() - pipelineStart)
                                           .count();
    printf("PASS b2 %s frames=%d elapsed_ms=%lld fps=%.2f\n", profile.displayName, received,
           static_cast<long long>(pipelineElapsed),
           pipelineElapsed > 0 ? received * 1000.0 / pipelineElapsed : 0.0);
    if (!outDir.empty() && lastFrame.image.valid()) {
        const std::string tag = std::string("b2-") + profile.id +
                                (modeIndex == 0 ? "" : "-full");
        I420Image preview;
        if (!YuvWriter::cropScaleI420(
                    lastFrame.image, profile.pixelArrayWidth, profile.pixelArrayHeight, 0, 0,
                    profile.pixelArrayWidth, profile.pixelArrayHeight, 640, 480, &preview,
                    &error)) {
            printf("FAIL b2 scale %s: %s\n", profile.displayName, error.c_str());
            pipeline.stop();
            return 1;
        }
        WritePpm(outDir + "/" + tag + "-640x480.ppm", preview);
        I420Image hd;
        if (YuvWriter::cropScaleI420(lastFrame.image, profile.pixelArrayWidth,
                                     profile.pixelArrayHeight, 0, 0, profile.pixelArrayWidth,
                                     profile.pixelArrayHeight, 1280, 720, &hd, &error)) {
            WritePpm(outDir + "/" + tag + "-1280x720.ppm", hd);
        }

        Characteristics characteristics(profile);
        Meta settings;
        if (characteristics.valid() &&
            characteristics.buildDefaultRequest(
                    ::aidl::android::hardware::camera::device::RequestTemplate::PREVIEW, &settings,
                    &error)) {
            ControlInputs request;
            request.jpegQuality = 90;
            request.jpegThumbnailQuality = 80;
            request.jpegThumbnailWidth = 160;
            request.jpegThumbnailHeight = 120;
            request.hasRequestId = true;
            request.requestId = 42;
            JpegWriter jpeg;
            const size_t capacity = 4 * 1024 * 1024;
            if (jpeg.prepare(lastFrame.image, profile, profile.pixelArrayWidth,
                             profile.pixelArrayHeight, 0, 0, profile.pixelArrayWidth,
                             profile.pixelArrayHeight, 640, 480, request, lastFrame.controls,
                             characteristics.metadata(), settings, plan.color, capacity,
                             &error)) {
                WriteFile(outDir + "/" + tag + ".jpg", jpeg.encodedData(),
                          jpeg.encodedSize());
                printf("JPEG %s bytes=%zu\n", profile.displayName, jpeg.encodedSize());
            } else {
                printf("FAIL b2 jpeg %s: %s\n", profile.displayName, error.c_str());
            }
        }
    }
    pipeline.stop();
    return 0;
}

bool HasMetaEntry(const Meta& meta, uint32_t tag, size_t minCount = 1) {
    return meta.find(tag).count >= minCount;
}

bool HasListedKey(const Meta& meta, uint32_t listTag, uint32_t key) {
    const camera_metadata_ro_entry entry = meta.find(listTag);
    if (entry.type != TYPE_INT32 || entry.count == 0) {
        return false;
    }
    for (size_t i = 0; i < entry.count; ++i) {
        if (static_cast<uint32_t>(entry.data.i32[i]) == key) {
            return true;
        }
    }
    return false;
}

int RunMetadataTest(const SensorProfile& profile) {
    using ::aidl::android::hardware::camera::device::RequestTemplate;
    using ::aidl::android::hardware::camera::device::Stream;
    using ::aidl::android::hardware::camera::device::StreamConfiguration;
    using ::aidl::android::hardware::camera::device::StreamConfigurationMode;
    using ::aidl::android::hardware::camera::device::StreamRotation;
    using ::aidl::android::hardware::camera::device::StreamType;

    Characteristics characteristics(profile);
    if (!characteristics.valid()) {
        printf("FAIL metadata %s: static characteristics invalid\n", profile.displayName);
        return 1;
    }
    const camera_metadata_t* raw = characteristics.metadata().getAndLock();
    size_t expectedSize = get_camera_metadata_size(raw);
    if (raw == nullptr || validate_camera_metadata_structure(raw, &expectedSize) != 0) {
        characteristics.metadata().unlock(raw);
        printf("FAIL metadata %s: static buffer validation failed\n", profile.displayName);
        return 1;
    }
    const size_t entries = get_camera_metadata_entry_count(raw);
    characteristics.metadata().unlock(raw);
    printf("metadata %s: static_entries=%zu bytes=%zu\n", profile.displayName, entries,
           expectedSize);

    for (const RequestTemplate tpl :
         {RequestTemplate::PREVIEW, RequestTemplate::STILL_CAPTURE,
          RequestTemplate::VIDEO_RECORD, RequestTemplate::VIDEO_SNAPSHOT}) {
        Meta tmpl;
        std::string error;
        if (!characteristics.buildDefaultRequest(tpl, &tmpl, &error)) {
            printf("FAIL metadata %s: template %d: %s\n", profile.displayName,
                   static_cast<int>(tpl), error.c_str());
            return 1;
        }
        ControlInputs parsed;
        if (!characteristics.parseRequestSettings(tmpl, &parsed, &error)) {
            printf("FAIL metadata %s: parse template %d: %s\n", profile.displayName,
                   static_cast<int>(tpl), error.c_str());
            return 1;
        }
        const auto fps = tmpl.find(ANDROID_CONTROL_AE_TARGET_FPS_RANGE);
        const int32_t expectedMinFps = tpl == RequestTemplate::VIDEO_RECORD ? 30 : 15;
        if (fps.type != TYPE_INT32 || fps.count != 2 || fps.data.i32[0] != expectedMinFps ||
            fps.data.i32[1] != 30) {
            printf("FAIL metadata %s: template %d has wrong FPS range\n", profile.displayName,
                   static_cast<int>(tpl));
            return 1;
        }
    }

    // Static capability and key consistency required by Camera2 CTS/VTS.
    const Meta& staticMeta = characteristics.metadata();
    const camera_metadata_ro_entry caps = staticMeta.find(ANDROID_REQUEST_AVAILABLE_CAPABILITIES);
    auto hasCapability = [&](uint8_t capability) {
        for (size_t i = 0; i < caps.count; ++i) {
            if (caps.data.u8[i] == capability) {
                return true;
            }
        }
        return false;
    };
    if (!hasCapability(ANDROID_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE) ||
        !hasCapability(ANDROID_REQUEST_AVAILABLE_CAPABILITIES_READ_SENSOR_SETTINGS) ||
        hasCapability(ANDROID_REQUEST_AVAILABLE_CAPABILITIES_MANUAL_SENSOR)) {
        printf("FAIL metadata %s: unexpected capability set\n", profile.displayName);
        return 1;
    }
    const camera_metadata_ro_entry aeModes =
            staticMeta.find(ANDROID_CONTROL_AE_AVAILABLE_MODES);
    const camera_metadata_ro_entry controlModes =
            staticMeta.find(ANDROID_CONTROL_AVAILABLE_MODES);
    if (aeModes.count != 1 || aeModes.data.u8[0] != ANDROID_CONTROL_AE_MODE_ON ||
        controlModes.count != 1 || controlModes.data.u8[0] != ANDROID_CONTROL_MODE_AUTO) {
        printf("FAIL metadata %s: manual control modes advertised without manual support\n",
               profile.displayName);
        return 1;
    }
    const uint32_t requiredRequestKeys[] = {
            ANDROID_CONTROL_AE_ANTIBANDING_MODE,
            ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION,
            ANDROID_CONTROL_AE_MODE,
            ANDROID_CONTROL_AE_TARGET_FPS_RANGE,
            ANDROID_CONTROL_AF_MODE,
            ANDROID_CONTROL_AF_TRIGGER,
            ANDROID_CONTROL_AWB_MODE,
            ANDROID_CONTROL_CAPTURE_INTENT,
            ANDROID_CONTROL_EFFECT_MODE,
            ANDROID_CONTROL_MODE,
            ANDROID_CONTROL_SCENE_MODE,
            ANDROID_CONTROL_VIDEO_STABILIZATION_MODE,
            ANDROID_CONTROL_ZOOM_RATIO,
            ANDROID_FLASH_MODE,
            ANDROID_JPEG_ORIENTATION,
            ANDROID_JPEG_QUALITY,
            ANDROID_JPEG_THUMBNAIL_QUALITY,
            ANDROID_JPEG_THUMBNAIL_SIZE,
            ANDROID_SCALER_CROP_REGION,
            ANDROID_STATISTICS_FACE_DETECT_MODE,
    };
    for (const uint32_t key : requiredRequestKeys) {
        if (!HasListedKey(staticMeta, ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS, key)) {
            printf("FAIL metadata %s: missing BC request key 0x%x\n", profile.displayName, key);
            return 1;
        }
    }
    const uint32_t requiredResultKeys[] = {
            ANDROID_SENSOR_TIMESTAMP,
            ANDROID_SENSOR_EXPOSURE_TIME,
            ANDROID_SENSOR_SENSITIVITY,
            ANDROID_SENSOR_FRAME_DURATION,
            ANDROID_SENSOR_ROLLING_SHUTTER_SKEW,
            ANDROID_CONTROL_AE_MODE,
            ANDROID_CONTROL_AE_LOCK,
            ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION,
            ANDROID_CONTROL_AE_TARGET_FPS_RANGE,
            ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER,
            ANDROID_CONTROL_AE_STATE,
            ANDROID_CONTROL_AWB_MODE,
            ANDROID_CONTROL_AWB_LOCK,
            ANDROID_CONTROL_AWB_STATE,
            ANDROID_CONTROL_AF_MODE,
            ANDROID_CONTROL_AF_TRIGGER,
            ANDROID_CONTROL_AF_STATE,
            ANDROID_CONTROL_MODE,
            ANDROID_CONTROL_SCENE_MODE,
            ANDROID_CONTROL_EFFECT_MODE,
            ANDROID_CONTROL_VIDEO_STABILIZATION_MODE,
            ANDROID_CONTROL_AE_ANTIBANDING_MODE,
            ANDROID_CONTROL_CAPTURE_INTENT,
            ANDROID_CONTROL_ZOOM_RATIO,
            ANDROID_FLASH_MODE,
            ANDROID_FLASH_STATE,
            ANDROID_LENS_APERTURE,
            ANDROID_LENS_FOCAL_LENGTH,
            ANDROID_LENS_FOCUS_DISTANCE,
            ANDROID_LENS_FOCUS_RANGE,
            ANDROID_LENS_OPTICAL_STABILIZATION_MODE,
            ANDROID_LENS_STATE,
            ANDROID_COLOR_CORRECTION_MODE,
            ANDROID_COLOR_CORRECTION_TRANSFORM,
            ANDROID_COLOR_CORRECTION_GAINS,
            ANDROID_COLOR_CORRECTION_ABERRATION_MODE,
            ANDROID_SCALER_CROP_REGION,
            ANDROID_REQUEST_PIPELINE_DEPTH,
            ANDROID_SENSOR_TEST_PATTERN_MODE,
            ANDROID_SHADING_MODE,
            ANDROID_STATISTICS_FACE_DETECT_MODE,
            ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE,
            ANDROID_STATISTICS_LENS_SHADING_MAP_MODE,
            ANDROID_STATISTICS_SCENE_FLICKER,
            ANDROID_EDGE_MODE,
            ANDROID_NOISE_REDUCTION_MODE,
            ANDROID_HOT_PIXEL_MODE,
            ANDROID_DISTORTION_CORRECTION_MODE,
    };
    for (const uint32_t key : requiredResultKeys) {
        if (!HasListedKey(staticMeta, ANDROID_REQUEST_AVAILABLE_RESULT_KEYS, key)) {
            printf("FAIL metadata %s: missing result key 0x%x from static list\n",
                   profile.displayName, key);
            return 1;
        }
    }
    const int32_t zoomRange[2] = {1, 1};
    const camera_metadata_ro_entry zoom = staticMeta.find(ANDROID_CONTROL_ZOOM_RATIO_RANGE);
    if (zoom.type != TYPE_FLOAT || zoom.count != 2 || zoom.data.f[0] != zoomRange[0] ||
        zoom.data.f[1] != zoomRange[1] ||
        !HasListedKey(staticMeta, ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS,
                      ANDROID_CONTROL_ZOOM_RATIO_RANGE)) {
        printf("FAIL metadata %s: invalid zoom ratio range metadata\n", profile.displayName);
        return 1;
    }

    CameraControls controls;
    controls.exposureLines = profile.modes[0].defaultExposure;
    controls.analogGain = profile.modes[0].defaultAnalogGain;
    controls.digitalGain = 1024;
    controls.exposureTimeNs = 10000000;
    controls.sensitivityIso = 100;
    controls.frameDurationNs = 33333333;
    controls.gainR = 1.0f;
    controls.gainG = 1.0f;
    controls.gainB = 1.0f;
    controls.colorGains = {1.0f, 1.0f, 1.0f, 1.0f};
    controls.aeMode = 1;
    controls.awbMode = 1;
    controls.controlMode = 1;
    controls.captureIntent = 1;
    const int32_t requestedCrop[] = {20, 12, 640, 480};
    Meta cropRequest;
    ControlInputs parsedCrop;
    std::string error;
    if (!characteristics.buildDefaultRequest(RequestTemplate::PREVIEW, &cropRequest, &error) ||
        cropRequest.update(ANDROID_SCALER_CROP_REGION, requestedCrop, 4) != 0 ||
        !characteristics.parseRequestSettings(cropRequest, &parsedCrop, &error) ||
        parsedCrop.cropLeft != 20 || parsedCrop.cropTop != 12 ||
        parsedCrop.cropRight != 660 || parsedCrop.cropBottom != 492) {
        printf("FAIL metadata %s: crop request: %s\n", profile.displayName, error.c_str());
        return 1;
    }
    const int32_t crop[] = {parsedCrop.cropLeft, parsedCrop.cropTop, parsedCrop.cropRight,
                            parsedCrop.cropBottom};
    WireMeta resultWire;
    if (!characteristics.makeResultMetadata(controls, crop, 123456789, &resultWire)) {
        printf("FAIL metadata %s: result metadata\n", profile.displayName);
        return 1;
    }
    Meta resultMeta;
    if (!ParseMetadata(resultWire, &resultMeta, /*allowEmpty=*/false, &error)) {
        printf("FAIL metadata %s: result metadata invalid: %s\n", profile.displayName,
               error.c_str());
        return 1;
    }
    for (const uint32_t key : requiredResultKeys) {
        if (!HasMetaEntry(resultMeta, key)) {
            printf("FAIL metadata %s: result metadata missing key 0x%x\n", profile.displayName,
                   key);
            return 1;
        }
    }
    const auto resultCrop = resultMeta.find(ANDROID_SCALER_CROP_REGION);
    if (resultCrop.type != TYPE_INT32 || resultCrop.count != 4 ||
        std::memcmp(resultCrop.data.i32, requestedCrop, sizeof(requestedCrop)) != 0) {
        printf("FAIL metadata %s: crop result did not preserve width and height\n",
               profile.displayName);
        return 1;
    }
    const auto resultZoom = resultMeta.find(ANDROID_CONTROL_ZOOM_RATIO);
    const auto resultFps = resultMeta.find(ANDROID_CONTROL_AE_TARGET_FPS_RANGE);
    const auto resultTransform = resultMeta.find(ANDROID_COLOR_CORRECTION_TRANSFORM);
    if (resultZoom.count != 1 || resultZoom.data.f[0] != 1.0f || resultFps.count != 2 ||
        resultFps.data.i32[0] != 15 || resultFps.data.i32[1] != 30 ||
        resultTransform.type != TYPE_RATIONAL || resultTransform.count != 9) {
        printf("FAIL metadata %s: invalid result zoom/fps/transform metadata\n",
               profile.displayName);
        return 1;
    }

    StreamConfiguration cfg;
    cfg.operationMode = StreamConfigurationMode::NORMAL_MODE;
    Stream yuv;
    yuv.id = 7;
    yuv.streamType = StreamType::OUTPUT;
    yuv.width = 640;
    yuv.height = 480;
    yuv.format = PixelFormat::YCBCR_420_888;
    yuv.dataSpace = Dataspace::UNKNOWN;
    yuv.rotation = StreamRotation::ROTATION_0;
    yuv.groupId = -1;
    Stream blob;
    blob.id = 9;
    blob.streamType = StreamType::OUTPUT;
    blob.width = 1280;
    blob.height = 720;
    blob.format = PixelFormat::BLOB;
    blob.dataSpace = Dataspace::JFIF;
    blob.rotation = StreamRotation::ROTATION_0;
    blob.groupId = -1;
    blob.bufferSize = 4 * 1024 * 1024;
    cfg.streams = {yuv, blob};
    StreamPlan plan;
    if (StreamPlan::build(profile, cfg, /*forConfigure=*/false,
                          /*withSessionSettings=*/false, &plan, &error) != Status::OK) {
        printf("FAIL metadata %s: StreamPlan valid combo: %s\n", profile.displayName,
               error.c_str());
        return 1;
    }
    auto makeStream = [](int32_t id, int32_t width, int32_t height, PixelFormat format) {
        Stream s;
        s.id = id;
        s.streamType = StreamType::OUTPUT;
        s.width = width;
        s.height = height;
        s.format = format;
        s.dataSpace = format == PixelFormat::BLOB ? Dataspace::JFIF : Dataspace::UNKNOWN;
        s.usage = BufferUsage::COMPOSER_OVERLAY;
        s.rotation = StreamRotation::ROTATION_0;
        s.groupId = -1;
        s.bufferSize = format == PixelFormat::BLOB ? 4 * 1024 * 1024 : 0;
        return s;
    };
    StreamConfiguration video = cfg;
    Stream encoder = makeStream(11, 640, 480, PixelFormat::IMPLEMENTATION_DEFINED);
    encoder.dataSpace = Dataspace::BT601_525;
    encoder.usage = BufferUsage::VIDEO_ENCODER;
    video.streams = {makeStream(10, 640, 480, PixelFormat::IMPLEMENTATION_DEFINED), encoder};
    if (StreamPlan::build(profile, video, /*forConfigure=*/true,
                          /*withSessionSettings=*/false, &plan, &error) != Status::OK ||
        !plan.color.valid || plan.color.bt709 || plan.color.fullRange) {
        printf("FAIL metadata %s: preview and NTSC encoder configuration: %s\n",
               profile.displayName, error.c_str());
        return 1;
    }
    video.streams[1].dataSpace = static_cast<Dataspace>(HAL_DATASPACE_BT601_525);
    if (StreamPlan::build(profile, video, /*forConfigure=*/true,
                          /*withSessionSettings=*/false, &plan, &error) != Status::OK ||
        !plan.color.valid || plan.color.bt709 || plan.color.fullRange) {
        printf("FAIL metadata %s: legacy encoder dataspace: %s\n",
               profile.displayName, error.c_str());
        return 1;
    }
    StreamConfiguration triple = cfg;
    triple.streams = {makeStream(11, 640, 480, PixelFormat::YCBCR_420_888),
                      makeStream(12, 640, 480, PixelFormat::IMPLEMENTATION_DEFINED),
                      makeStream(13, static_cast<int32_t>(profile.pixelArrayWidth),
                                 static_cast<int32_t>(profile.pixelArrayHeight), PixelFormat::BLOB)};
    if (StreamPlan::build(profile, triple, /*forConfigure=*/true,
                          /*withSessionSettings=*/false, &plan, &error) != Status::OK) {
        printf("FAIL metadata %s: 2xYUV+JPEG mandatory combo rejected: %s\n",
               profile.displayName, error.c_str());
        return 1;
    }
    StreamConfiguration tooMany = cfg;
    tooMany.streams = {makeStream(21, 640, 480, PixelFormat::YCBCR_420_888),
                       makeStream(22, 640, 480, PixelFormat::YCBCR_420_888),
                       makeStream(23, 640, 480, PixelFormat::YCBCR_420_888)};
    if (StreamPlan::build(profile, tooMany, /*forConfigure=*/true,
                          /*withSessionSettings=*/false, &plan, &error) !=
        Status::ILLEGAL_ARGUMENT) {
        printf("FAIL metadata %s: 3 processed streams accepted\n", profile.displayName);
        return 1;
    }
    StreamConfiguration duplicateIds = cfg;
    duplicateIds.streams = {makeStream(31, 640, 480, PixelFormat::YCBCR_420_888),
                            makeStream(31, 640, 480, PixelFormat::BLOB)};
    if (StreamPlan::build(profile, duplicateIds, /*forConfigure=*/true,
                          /*withSessionSettings=*/false, &plan, &error) !=
        Status::ILLEGAL_ARGUMENT) {
        printf("FAIL metadata %s: duplicate stream IDs accepted\n", profile.displayName);
        return 1;
    }
    WireMeta sessionMeta;
    if (characteristics.getSessionCharacteristics(cfg, &sessionMeta, &error) != Status::OK) {
        printf("FAIL metadata %s: session characteristics: %s\n", profile.displayName,
               error.c_str());
        return 1;
    }
    Stream bad = yuv;
    bad.width = 4096;
    bad.height = 2160;
    StreamConfiguration badCfg = cfg;
    badCfg.streams = {bad};
    if (StreamPlan::build(profile, badCfg, false, false, &plan, &error) !=
        Status::ILLEGAL_ARGUMENT) {
        printf("FAIL metadata %s: unsupported 4096x2160 was accepted\n", profile.displayName);
        return 1;
    }
    // Full default template as sessionParams must be accepted (VTS does this).
    Meta previewTemplate;
    if (!characteristics.buildDefaultRequest(RequestTemplate::PREVIEW, &previewTemplate,
                                             &error)) {
        printf("FAIL metadata %s: preview template for sessionParams: %s\n",
               profile.displayName, error.c_str());
        return 1;
    }
    WireMeta sessionWire;
    if (!SerializeMetadata(previewTemplate, &sessionWire)) {
        printf("FAIL metadata %s: serialize sessionParams\n", profile.displayName);
        return 1;
    }
    cfg.sessionParams = sessionWire;
    if (StreamPlan::build(profile, cfg, /*forConfigure=*/true, /*withSessionSettings=*/true,
                          &plan, &error) != Status::OK) {
        printf("FAIL metadata %s: configure with sessionParams rejected: %s\n",
               profile.displayName, error.c_str());
        return 1;
    }

    // Every advertised stream must be configurable with the generic HW
    // composer usage and a full template as session params (VTS provider test).
    for (const auto& size : StreamPlan::supportedSizes(profile)) {
        const PixelFormat formats[] = {PixelFormat::YCBCR_420_888,
                                       PixelFormat::IMPLEMENTATION_DEFINED,
                                       PixelFormat::BLOB};
        for (const PixelFormat format : formats) {
            Stream s;
            s.id = 3;
            s.streamType = StreamType::OUTPUT;
            s.width = size.width;
            s.height = size.height;
            s.format = format;
            s.dataSpace = format == PixelFormat::BLOB ? Dataspace::JFIF : Dataspace::UNKNOWN;
            s.usage = BufferUsage::COMPOSER_OVERLAY;
            s.rotation = StreamRotation::ROTATION_0;
            s.groupId = -1;
            s.bufferSize = format == PixelFormat::BLOB ? 16 * 1024 * 1024 : 0;
            StreamConfiguration one;
            one.operationMode = StreamConfigurationMode::NORMAL_MODE;
            one.streams = {s};
            one.sessionParams = sessionWire;
            if (StreamPlan::build(profile, one, /*forConfigure=*/false,
                                  /*withSessionSettings=*/true, &plan, &error) != Status::OK) {
                printf("FAIL metadata %s: advertised stream fmt=0x%x %dx%d rejected: %s\n",
                       profile.displayName, static_cast<int>(format), size.width, size.height,
                       error.c_str());
                return 1;
            }
        }
    }

    printf("PASS metadata %s (templates/result/session/stream-plan/vts-streams)\n",
           profile.displayName);
    return 0;
}

int RunReplay(const SensorProfile& profile, const std::string& rawPath, int width, int height,
              int stride, const std::string& outDir) {
    FILE* f = fopen(rawPath.c_str(), "rb");
    if (f == nullptr) {
        printf("FAIL replay open %s: %s\n", rawPath.c_str(), strerror(errno));
        return 1;
    }
    fseek(f, 0, SEEK_END);
    const long size = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (size <= 0 || size > 64 * 1024 * 1024) {
        fclose(f);
        printf("FAIL replay bad size\n");
        return 1;
    }
    std::vector<uint8_t> rawData(static_cast<size_t>(size));
    if (fread(rawData.data(), 1, rawData.size(), f) != rawData.size()) {
        fclose(f);
        printf("FAIL replay short read\n");
        return 1;
    }
    fclose(f);

    RawFrameView raw;
    raw.data = rawData.data();
    raw.mappedLength = rawData.size();
    raw.bytesUsed = rawData.size();
    raw.width = static_cast<uint32_t>(width);
    raw.height = static_cast<uint32_t>(height);
    raw.stride = static_cast<uint32_t>(stride);
    raw.fourcc = V4L2_PIX_FMT_SGRBG10;
    raw.timestampNs = 1234567890000LL;

    RawIsp isp;
    RawStats stats;
    std::string error;
    if (!isp.analyze(raw, profile.blackLevel, profile.whiteLevel, &stats, &error)) {
        printf("FAIL replay analyze: %s\n", error.c_str());
        return 1;
    }
    const double meanR = std::max(1.0, stats.meanR - profile.blackLevel);
    const double meanG = std::max(1.0, stats.meanG - profile.blackLevel);
    const double meanB = std::max(1.0, stats.meanB - profile.blackLevel);
    IspParams params;
    params.blackLevel = profile.blackLevel;
    params.whiteLevel = profile.whiteLevel;
    params.gainR = static_cast<float>(std::clamp(meanG / meanR, 0.25, 4.0));
    params.gainB = static_cast<float>(std::clamp(meanG / meanB, 0.25, 4.0));
    I420Image full;
    if (!isp.render(raw, params, &full, &error)) {
        printf("FAIL replay render: %s\n", error.c_str());
        return 1;
    }
    I420Image preview;
    if (!YuvWriter::cropScaleI420(full, profile.pixelArrayWidth, profile.pixelArrayHeight, 0, 0,
                                  profile.pixelArrayWidth, profile.pixelArrayHeight, 640, 480,
                                  &preview, &error)) {
        printf("FAIL replay scale: %s\n", error.c_str());
        return 1;
    }
    WritePpm(outDir + "/replay-" + profile.id + ".ppm", preview);

    Characteristics characteristics(profile);
    Meta settings;
    if (!characteristics.valid() ||
        !characteristics.buildDefaultRequest(
                ::aidl::android::hardware::camera::device::RequestTemplate::PREVIEW, &settings,
                &error)) {
        printf("FAIL replay characteristics: %s\n", error.c_str());
        return 1;
    }
    CameraControls controls;
    controls.exposureLines = profile.modes[0].defaultExposure;
    controls.analogGain = profile.modes[0].defaultAnalogGain;
    controls.digitalGain = 1024;
    controls.exposureTimeNs = 33333333;
    controls.sensitivityIso = 100;
    controls.frameDurationNs = 33333333;
    controls.gainR = params.gainR;
    controls.gainG = 1.0f;
    controls.gainB = params.gainB;
    controls.colorGains = {params.gainR, 1.0f, 1.0f, params.gainB};
    controls.aeMode = 1;
    controls.awbMode = 1;
    controls.controlMode = 1;
    controls.captureIntent = 1;
    ControlInputs inputs;
    inputs.jpegQuality = 90;
    inputs.jpegThumbnailQuality = 80;
    inputs.jpegThumbnailWidth = 160;
    inputs.jpegThumbnailHeight = 120;
    JpegWriter jpeg;
    const StreamColorConfig color{false, false, true};
    const size_t capacity = 8 * 1024 * 1024;
    if (!jpeg.prepare(full, profile, profile.pixelArrayWidth, profile.pixelArrayHeight, 0, 0,
                      profile.pixelArrayWidth, profile.pixelArrayHeight, 640, 480, inputs,
                      controls, characteristics.metadata(), settings, color, capacity, &error)) {
        printf("FAIL replay jpeg: %s\n", error.c_str());
        return 1;
    }
    WriteFile(outDir + "/replay-" + profile.id + ".jpg", jpeg.encodedData(), jpeg.encodedSize());
    printf("PASS replay %s meanRGB=%.2f/%.2f/%.2f awb=%.2f/%.2f ppm=%dx%d jpeg=%zu\n",
           profile.displayName, stats.meanR, stats.meanG, stats.meanB, params.gainR,
           params.gainB, preview.width, preview.height, jpeg.encodedSize());
    return 0;
}

int RunBench(const SensorProfile& profile, const std::string& rawPath, int width, int height,
             int stride, int iterations) {
    FILE* f = fopen(rawPath.c_str(), "rb");
    if (f == nullptr) {
        printf("FAIL bench open %s: %s\n", rawPath.c_str(), strerror(errno));
        return 1;
    }
    std::vector<uint8_t> rawData(static_cast<size_t>(stride) * height);
    if (fread(rawData.data(), 1, rawData.size(), f) != rawData.size()) {
        fclose(f);
        printf("FAIL bench short read\n");
        return 1;
    }
    fclose(f);
    RawFrameView raw;
    raw.data = rawData.data();
    raw.mappedLength = rawData.size();
    raw.bytesUsed = rawData.size();
    raw.width = static_cast<uint32_t>(width);
    raw.height = static_cast<uint32_t>(height);
    raw.stride = static_cast<uint32_t>(stride);
    raw.fourcc = V4L2_PIX_FMT_SGRBG10;
    RawIsp isp;
    IspParams params;
    params.blackLevel = profile.blackLevel;
    params.whiteLevel = profile.whiteLevel;
    params.gainR = 1.5f;
    params.gainB = 1.9f;
    RawStats stats;
    I420Image image;
    std::string error;
    // Warm up.
    isp.analyze(raw, profile.blackLevel, profile.whiteLevel, &stats, &error);
    isp.render(raw, params, &image, &error);
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < iterations; ++i) {
        isp.analyze(raw, profile.blackLevel, profile.whiteLevel, &stats, &error);
    }
    auto t1 = std::chrono::steady_clock::now();
    for (int i = 0; i < iterations; ++i) {
        isp.render(raw, params, &image, &error);
    }
    auto t2 = std::chrono::steady_clock::now();
    const double analyzeMs = std::chrono::duration<double, std::milli>(t1 - t0).count() / iterations;
    const double renderMs = std::chrono::duration<double, std::milli>(t2 - t1).count() / iterations;
    printf("BENCH %s analyze_ms=%.2f render_ms=%.2f\n", profile.displayName, analyzeMs, renderMs);
    return 0;
}

const SensorProfile* SelectSensor(const std::string& name) {
    if (name == "rear" || name == "0") {
        return &kRearSensor;
    }
    if (name == "front" || name == "1") {
        return &kFrontSensor;
    }
    return nullptr;
}

}  // namespace
}  // namespace pvhk4

int main(int argc, char** argv) {
    using namespace pvhk4;
    if (argc < 2) {
        printf("usage: %s probe|metadata|b1|b1full|b2|b2full|step|stepfull|replay|all [rear|front] [frames] [outdir]\n", argv[0]);
        return 2;
    }
    const std::string mode = argv[1];
    if (mode == "bench") {
        if (argc < 8) {
            printf("usage: %s bench rear|front raw w h stride iters\n", argv[0]);
            return 2;
        }
        const SensorProfile* profile = SelectSensor(argv[2]);
        if (profile == nullptr) {
            return 2;
        }
        return RunBench(*profile, argv[3], atoi(argv[4]), atoi(argv[5]), atoi(argv[6]),
                        std::max(1, atoi(argv[7])));
    }
    if (mode == "replay") {
        if (argc < 7) {
            printf("usage: %s replay rear|front raw w h stride [outdir]\n", argv[0]);
            return 2;
        }
        const SensorProfile* profile = SelectSensor(argv[2]);
        if (profile == nullptr) {
            return 2;
        }
        return RunReplay(*profile, argv[3], atoi(argv[4]), atoi(argv[5]), atoi(argv[6]),
                         argc >= 8 ? argv[7] : "/data/local/tmp");
    }
    const SensorProfile* onlySensor = nullptr;
    int frames = 30;
    std::string outDir = "/data/local/tmp";
    if (argc >= 3 && std::string(argv[2]) != "all") {
        onlySensor = SelectSensor(argv[2]);
        if (onlySensor == nullptr) {
            printf("unknown sensor %s\n", argv[2]);
            return 2;
        }
    }
    if (argc >= 4) {
        frames = std::max(1, atoi(argv[3]));
    }
    if (argc >= 5) {
        outDir = argv[4];
    }

    if (mode == "probe") {
        return RunProbe();
    }
    if (mode == "metadata") {
        int failures = 0;
        if (onlySensor != nullptr) {
            failures += RunMetadataTest(*onlySensor);
        } else {
            failures += RunMetadataTest(kRearSensor);
            failures += RunMetadataTest(kFrontSensor);
        }
        return failures == 0 ? 0 : 1;
    }
    int failures = 0;
    std::vector<const SensorProfile*> sensors;
    if (onlySensor != nullptr) {
        sensors.push_back(onlySensor);
    } else {
        sensors = {&kRearSensor, &kFrontSensor};
    }
    for (const SensorProfile* profile : sensors) {
        if (mode == "b1" || mode == "all") {
            failures += RunB1(*profile, 0, frames, outDir);
        }
        if (mode == "b1full") {
            failures += RunB1(*profile, 1, frames, outDir);
        }
        if (mode == "step") {
            failures += RunStepTest(*profile, 0);
        }
        if (mode == "stepfull") {
            failures += RunStepTest(*profile, 1);
        }
        if (mode == "sweep") {
            failures += RunSweep(*profile);
        }
        if (mode == "b2" || mode == "all") {
            failures += RunB2(*profile, frames, outDir, 0);
        }
        if (mode == "b2full") {
            failures += RunB2(*profile, frames, outDir, 1);
        }
    }
    return failures == 0 ? 0 : 1;
}
