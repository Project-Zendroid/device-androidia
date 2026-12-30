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

#include <array>
#include <cstdint>
#include <string_view>

namespace pvhk4 {

// The two sensors are exposed as separate, mutually exclusive internal cameras.
// Keep these IDs stable: Camera2 exposes them as internal/0 (rear) and
// internal/1 (front).
struct SensorMode {
    uint32_t width;
    uint32_t height;
    uint32_t stride;
    int32_t defaultExposure;
    int32_t defaultAnalogGain;
    int32_t defaultDigitalGain;
    int64_t nominalFrameDurationNs;

    // Sensor line-timing model. nominalFrameDurationNs is the measured 30 fps
    // frame cadence at defaultVblank; SensorControls derives the control-unit
    // line time from height + defaultVblank. exposureMargin is the driver's
    // maximum exposure guard in the same control units. exposureShift matches
    // the driver's VTS/exposure shift (OV08X40 full mode uses shift 1).
    int32_t defaultVblank;
    int32_t exposureMargin;
    int32_t exposureShift;
    // Number of V4L2 sequences after a control write before the frame starts
    // reflecting the new setting. Measured per sensor/mode on PVHK4.
    int32_t controlLatencySequences;
};

struct SensorProfile {
    const char* id;
    const char* displayName;
    const char* entityPrefix;
    uint32_t csiPort;
    bool frontFacing;
    int32_t orientation;  // Android SENSOR_ORIENTATION in degrees.

    // Full active pixel array. Smaller modes are binned views of this array.
    uint32_t pixelArrayWidth;
    uint32_t pixelArrayHeight;

    // Calibration placeholders for geometry and optics. They are grouped here
    // so a calibrated per-device profile can replace them without touching the
    // request path.
    float physicalWidthMm;
    float physicalHeightMm;
    float focalLengthMm;
    float aperture;

    int32_t maxAnalogGain;
    int32_t blackLevel;
    int32_t whiteLevel;

    std::array<SensorMode, 2> modes;  // 0 = small, 1 = full
};

inline constexpr SensorProfile kRearSensor{
        .id = "0",
        .displayName = "OV8856",
        .entityPrefix = "ov8856 ",
        .csiPort = 2,
        .frontFacing = false,
        .orientation = 0,
        .pixelArrayWidth = 3280,
        .pixelArrayHeight = 2464,
        .physicalWidthMm = 3.67f,
        .physicalHeightMm = 2.76f,
        .focalLengthMm = 3.0f,
        .aperture = 2.0f,
        .maxAnalogGain = 2047,
        .blackLevel = 64,
        .whiteLevel = 1023,
        .modes = {{
                {.width = 1640,
                 .height = 1232,
                 .stride = 3328,
                 .defaultExposure = 840,
                 .defaultAnalogGain = 640,
                 .defaultDigitalGain = 1024,
                 .nominalFrameDurationNs = 33333333,
                 .defaultVblank = 24,
                 .exposureMargin = 6,
                 .exposureShift = 0,
                 .controlLatencySequences = 3},
                {.width = 3280,
                 .height = 2464,
                 .stride = 6592,
                 .defaultExposure = 1960,
                 .defaultAnalogGain = 640,
                 .defaultDigitalGain = 1024,
                 .nominalFrameDurationNs = 33333333,
                 .defaultVblank = 24,
                 .exposureMargin = 6,
                 .exposureShift = 0,
                 .controlLatencySequences = 3},
        }},
};

inline constexpr SensorProfile kFrontSensor{
        .id = "1",
        .displayName = "OV08X40",
        .entityPrefix = "ov08x40 ",
        .csiPort = 0,
        .frontFacing = true,
        .orientation = 0,
        .pixelArrayWidth = 3856,
        .pixelArrayHeight = 2416,
        .physicalWidthMm = 4.32f,
        .physicalHeightMm = 2.71f,
        .focalLengthMm = 2.8f,
        .aperture = 2.2f,
        .maxAnalogGain = 1984,
        .blackLevel = 64,
        .whiteLevel = 1023,
        .modes = {{
                {.width = 1928,
                 .height = 1208,
                 .stride = 3904,
                 .defaultExposure = 260,
                 .defaultAnalogGain = 128,
                 .defaultDigitalGain = 1024,
                 .nominalFrameDurationNs = 33333333,
                 .defaultVblank = 3236,
                 .exposureMargin = 2,
                 .exposureShift = 0,
                 .controlLatencySequences = 2},
                {.width = 3856,
                 .height = 2416,
                 .stride = 7744,
                 .defaultExposure = 420,
                 .defaultAnalogGain = 128,
                 .defaultDigitalGain = 1024,
                 .nominalFrameDurationNs = 33333333,
                 .defaultVblank = 84,
                 .exposureMargin = 8,
                 .exposureShift = 1,
                 .controlLatencySequences = 3},
        }},
};

inline constexpr std::array<const SensorProfile*, 2> kSensors{&kRearSensor, &kFrontSensor};

inline constexpr int32_t kDefaultIsoCode = 128;
inline constexpr int32_t kDefaultDigitalGainCode = 1024;
inline constexpr int32_t kBaseIso = 100;

inline const SensorProfile* findSensorById(std::string_view id) {
    for (const auto* profile : kSensors) {
        if (id == profile->id) {
            return profile;
        }
    }
    return nullptr;
}

inline const SensorProfile* findSensorByPrefix(std::string_view entityName) {
    for (const auto* profile : kSensors) {
        if (entityName.rfind(profile->entityPrefix, 0) == 0) {
            return profile;
        }
    }
    return nullptr;
}

}  // namespace pvhk4
