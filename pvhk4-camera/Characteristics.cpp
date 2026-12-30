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

#include "Characteristics.h"

#include <algorithm>
#include <cmath>
#include <set>
#include <vector>

#include <log/log.h>

#include <aidl/android/hardware/graphics/common/PixelFormat.h>
#include <system/camera_metadata.h>

#include "MetadataUtils.h"
#include "StreamPlan.h"

namespace pvhk4 {
namespace {

using ::aidl::android::hardware::graphics::common::PixelFormat;

template <typename T>
bool Put(Meta* meta, uint32_t tag, std::initializer_list<T> values) {
    std::vector<T> data(values);
    return meta->update(tag, data.data(), data.size()) == 0;
}

bool PutSingleByte(Meta* meta, uint32_t tag, uint8_t value) {
    return meta->update(tag, &value, 1) == 0;
}

bool PutSingleInt32(Meta* meta, uint32_t tag, int32_t value) {
    return meta->update(tag, &value, 1) == 0;
}

bool PutSingleInt64(Meta* meta, uint32_t tag, int64_t value) {
    return meta->update(tag, &value, 1) == 0;
}

bool PutSingleFloat(Meta* meta, uint32_t tag, float value) {
    return meta->update(tag, &value, 1) == 0;
}

bool PutSingleDouble(Meta* meta, uint32_t tag, double value) {
    return meta->update(tag, &value, 1) == 0;
}

bool PutRational(Meta* meta, uint32_t tag, int32_t numerator, int32_t denominator) {
    camera_metadata_rational_t value{};
    value.numerator = numerator;
    value.denominator = denominator;
    return meta->update(tag, &value, 1) == 0;
}

int64_t LineTimeForMode(const SensorMode& mode) {
    const int64_t totalLines =
            static_cast<int64_t>(mode.height) + std::max<int32_t>(0, mode.defaultVblank);
    return std::max<int64_t>(1, mode.nominalFrameDurationNs / std::max<int64_t>(1, totalLines));
}

int32_t MaxIsoForProfile(const SensorProfile& profile) {
    return static_cast<int32_t>(kBaseIso * static_cast<double>(profile.maxAnalogGain) /
                                kDefaultIsoCode + 0.5);
}

bool EnumByte(const camera_metadata_ro_entry& entry, uint8_t value) {
    return entry.count == 1 && entry.data.u8[0] == value;
}

}  // namespace

Characteristics::Characteristics(const SensorProfile& profile)
    : profile_(profile), metadata_(BuildStaticMetadata(profile)) {
    valid_ = !metadata_.isEmpty();
}

void Characteristics::ComputeExposureRange(const SensorProfile& profile, int64_t* minNs,
                                           int64_t* maxNs) {
    int64_t globalMin = INT64_MAX;
    int64_t globalMax = 0;
    const int32_t minLines = profile.frontFacing ? 4 : 6;
    for (const SensorMode& mode : profile.modes) {
        const int64_t lineTime = LineTimeForMode(mode);
        const int64_t totalLines =
                static_cast<int64_t>(mode.height) + std::max<int32_t>(0, mode.defaultVblank);
        const int64_t modeMaxLines =
                std::max<int64_t>(minLines, totalLines - mode.exposureMargin);
        globalMin = std::min(globalMin, static_cast<int64_t>(minLines) * lineTime);
        globalMax = std::max(globalMax, modeMaxLines * lineTime);
    }
    if (globalMin == INT64_MAX) {
        globalMin = 50000;
    }
    *minNs = globalMin;
    *maxNs = std::max(globalMax, globalMin + 1000000);
}

Meta Characteristics::BuildStaticMetadata(const SensorProfile& profile) {
    Meta m(128, 8192);
    bool ok = true;

    // Color correction.
    ok = ok && Put<uint8_t>(&m, ANDROID_COLOR_CORRECTION_AVAILABLE_ABERRATION_MODES,
                            {ANDROID_COLOR_CORRECTION_ABERRATION_MODE_OFF});
    ok = ok && Put<uint8_t>(&m, ANDROID_COLOR_CORRECTION_AVAILABLE_MODES,
                            {ANDROID_COLOR_CORRECTION_MODE_FAST});

    // Control.
    ok = ok && Put<uint8_t>(&m, ANDROID_CONTROL_AE_AVAILABLE_ANTIBANDING_MODES,
                            {ANDROID_CONTROL_AE_ANTIBANDING_MODE_OFF,
                             ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO});
    ok = ok && Put<uint8_t>(&m, ANDROID_CONTROL_AE_AVAILABLE_MODES,
                            {ANDROID_CONTROL_AE_MODE_ON});
    ok = ok && Put<uint8_t>(&m, ANDROID_CONTROL_AE_AVAILABLE_PRIORITY_MODES,
                            {ANDROID_CONTROL_AE_PRIORITY_MODE_OFF});
    ok = ok && Put<int32_t>(&m, ANDROID_CONTROL_AE_AVAILABLE_TARGET_FPS_RANGES, {15, 30, 30, 30});
    ok = ok && Put<int32_t>(&m, ANDROID_CONTROL_AE_COMPENSATION_RANGE, {-6, 6});
    ok = ok && PutRational(&m, ANDROID_CONTROL_AE_COMPENSATION_STEP, 1, 3);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AE_LOCK_AVAILABLE,
                             ANDROID_CONTROL_AE_LOCK_AVAILABLE_TRUE);
    ok = ok && Put<uint8_t>(&m, ANDROID_CONTROL_AF_AVAILABLE_MODES,
                            {ANDROID_CONTROL_AF_MODE_OFF});
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AUTOFRAMING_AVAILABLE,
                             ANDROID_CONTROL_AUTOFRAMING_AVAILABLE_FALSE);
    ok = ok && Put<uint8_t>(&m, ANDROID_CONTROL_AWB_AVAILABLE_MODES,
                            {ANDROID_CONTROL_AWB_MODE_OFF, ANDROID_CONTROL_AWB_MODE_AUTO});
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AWB_LOCK_AVAILABLE,
                             ANDROID_CONTROL_AWB_LOCK_AVAILABLE_TRUE);
    ok = ok && Put<uint8_t>(&m, ANDROID_CONTROL_AVAILABLE_EFFECTS,
                            {ANDROID_CONTROL_EFFECT_MODE_OFF});
    ok = ok && Put<uint8_t>(&m, ANDROID_CONTROL_AVAILABLE_MODES,
                            {ANDROID_CONTROL_MODE_AUTO});
    ok = ok && Put<uint8_t>(&m, ANDROID_CONTROL_AVAILABLE_SCENE_MODES,
                            {ANDROID_CONTROL_SCENE_MODE_DISABLED});
    ok = ok && Put<uint8_t>(&m, ANDROID_CONTROL_AVAILABLE_VIDEO_STABILIZATION_MODES,
                            {ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_OFF});
    ok = ok && Put<int32_t>(&m, ANDROID_CONTROL_MAX_REGIONS, {0, 0, 0});
    ok = ok && Put<float>(&m, ANDROID_CONTROL_ZOOM_RATIO_RANGE, {1.0f, 1.0f});

    // Post-processing blocks we do not implement.
    ok = ok && Put<uint8_t>(&m, ANDROID_EDGE_AVAILABLE_EDGE_MODES,
                            {ANDROID_EDGE_MODE_OFF});
    ok = ok && PutSingleByte(&m, ANDROID_FLASH_INFO_AVAILABLE,
                             ANDROID_FLASH_INFO_AVAILABLE_FALSE);
    ok = ok && Put<uint8_t>(&m, ANDROID_HOT_PIXEL_AVAILABLE_HOT_PIXEL_MODES,
                            {ANDROID_HOT_PIXEL_MODE_OFF});
    ok = ok && Put<int32_t>(&m, ANDROID_JPEG_AVAILABLE_THUMBNAIL_SIZES,
                            {0, 0, 160, 120, 320, 240, 640, 480});
    ok = ok && PutSingleInt32(&m, ANDROID_JPEG_MAX_SIZE, 16 * 1024 * 1024);
    ok = ok && Put<uint8_t>(&m, ANDROID_NOISE_REDUCTION_AVAILABLE_NOISE_REDUCTION_MODES,
                            {ANDROID_NOISE_REDUCTION_MODE_OFF});

    // Lens: fixed focus.
    ok = ok && PutSingleByte(&m, ANDROID_LENS_FACING,
                             profile.frontFacing ? ANDROID_LENS_FACING_FRONT
                                                 : ANDROID_LENS_FACING_BACK);
    ok = ok && Put<float>(&m, ANDROID_LENS_INFO_AVAILABLE_APERTURES, {profile.aperture});
    ok = ok && Put<float>(&m, ANDROID_LENS_INFO_AVAILABLE_FOCAL_LENGTHS,
                          {profile.focalLengthMm});
    ok = ok && Put<uint8_t>(&m, ANDROID_LENS_INFO_AVAILABLE_OPTICAL_STABILIZATION,
                            {ANDROID_LENS_OPTICAL_STABILIZATION_MODE_OFF});
    ok = ok && PutSingleFloat(&m, ANDROID_LENS_INFO_HYPERFOCAL_DISTANCE, 0.0f);
    ok = ok && PutSingleFloat(&m, ANDROID_LENS_INFO_MINIMUM_FOCUS_DISTANCE, 0.0f);
    ok = ok && PutSingleByte(&m, ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION,
                             ANDROID_LENS_INFO_FOCUS_DISTANCE_CALIBRATION_UNCALIBRATED);

    // Request limits and capabilities.
    ok = ok && Put<int32_t>(&m, ANDROID_REQUEST_MAX_NUM_OUTPUT_STREAMS, {0, 2, 1});
    ok = ok && PutSingleInt32(&m, ANDROID_REQUEST_MAX_NUM_INPUT_STREAMS, 0);
    ok = ok && PutSingleInt32(&m, ANDROID_REQUEST_PARTIAL_RESULT_COUNT, 1);
    ok = ok && PutSingleByte(&m, ANDROID_REQUEST_PIPELINE_MAX_DEPTH, 3);
    ok = ok && Put<uint8_t>(&m, ANDROID_REQUEST_AVAILABLE_CAPABILITIES,
                            {ANDROID_REQUEST_AVAILABLE_CAPABILITIES_BACKWARD_COMPATIBLE,
                             ANDROID_REQUEST_AVAILABLE_CAPABILITIES_READ_SENSOR_SETTINGS});

    // Scaler output table. The same table drives StreamPlan and the static map.
    const auto& sizes = StreamPlan::supportedSizes(profile);
    const PixelFormat formats[] = {PixelFormat::YCBCR_420_888,
                                   PixelFormat::IMPLEMENTATION_DEFINED, PixelFormat::BLOB};
    std::vector<int32_t> streamConfigs;
    std::vector<int64_t> minDurations;
    std::vector<int64_t> stallDurations;
    for (const auto& size : sizes) {
        for (const PixelFormat format : formats) {
            const int32_t fmt = static_cast<int32_t>(format);
            streamConfigs.insert(streamConfigs.end(),
                                 {fmt, size.width, size.height,
                                  ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS_OUTPUT});
            minDurations.insert(minDurations.end(),
                                {fmt, size.width, size.height, size.minFrameDurationNs});
            const int64_t stall =
                    format == PixelFormat::BLOB ? size.stallDurationNs : 0;
            stallDurations.insert(stallDurations.end(),
                                  {fmt, size.width, size.height, stall});
        }
    }
    ok = ok && m.update(ANDROID_SCALER_AVAILABLE_STREAM_CONFIGURATIONS, streamConfigs.data(),
                        streamConfigs.size()) == 0;
    ok = ok && m.update(ANDROID_SCALER_AVAILABLE_MIN_FRAME_DURATIONS, minDurations.data(),
                        minDurations.size()) == 0;
    ok = ok && m.update(ANDROID_SCALER_AVAILABLE_STALL_DURATIONS, stallDurations.data(),
                        stallDurations.size()) == 0;
    ok = ok && PutSingleFloat(&m, ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, 1.0f);
    ok = ok && PutSingleByte(&m, ANDROID_SCALER_CROPPING_TYPE,
                             ANDROID_SCALER_CROPPING_TYPE_CENTER_ONLY);
    ok = ok && Put<uint8_t>(&m, ANDROID_SCALER_AVAILABLE_ROTATE_AND_CROP_MODES,
                            {ANDROID_SCALER_ROTATE_AND_CROP_NONE});

    // Sensor information.
    int64_t exposureMinNs = 0;
    int64_t exposureMaxNs = 0;
    ComputeExposureRange(profile, &exposureMinNs, &exposureMaxNs);
    const int32_t maxIso = MaxIsoForProfile(profile);
    ok = ok && PutSingleInt32(&m, ANDROID_SENSOR_ORIENTATION, profile.orientation);
    ok = ok && Put<int32_t>(&m, ANDROID_SENSOR_BLACK_LEVEL_PATTERN,
                            {profile.blackLevel, profile.blackLevel, profile.blackLevel,
                             profile.blackLevel});
    ok = ok && Put<int32_t>(&m, ANDROID_SENSOR_INFO_ACTIVE_ARRAY_SIZE,
                            {0, 0, static_cast<int32_t>(profile.pixelArrayWidth),
                             static_cast<int32_t>(profile.pixelArrayHeight)});
    ok = ok && Put<int32_t>(&m, ANDROID_SENSOR_INFO_PRE_CORRECTION_ACTIVE_ARRAY_SIZE,
                            {0, 0, static_cast<int32_t>(profile.pixelArrayWidth),
                             static_cast<int32_t>(profile.pixelArrayHeight)});
    ok = ok && Put<int32_t>(&m, ANDROID_SENSOR_INFO_PIXEL_ARRAY_SIZE,
                            {static_cast<int32_t>(profile.pixelArrayWidth),
                             static_cast<int32_t>(profile.pixelArrayHeight)});
    ok = ok && Put<float>(&m, ANDROID_SENSOR_INFO_PHYSICAL_SIZE,
                          {profile.physicalWidthMm, profile.physicalHeightMm});
    ok = ok && Put<int64_t>(&m, ANDROID_SENSOR_INFO_EXPOSURE_TIME_RANGE,
                            {exposureMinNs, exposureMaxNs});
    ok = ok && PutSingleInt64(&m, ANDROID_SENSOR_INFO_MAX_FRAME_DURATION, 66666666LL);
    ok = ok && Put<int32_t>(&m, ANDROID_SENSOR_INFO_SENSITIVITY_RANGE,
                            {kBaseIso, maxIso});
    ok = ok && PutSingleInt32(&m, ANDROID_SENSOR_MAX_ANALOG_SENSITIVITY, maxIso);
    ok = ok && PutSingleByte(&m, ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT,
                             ANDROID_SENSOR_INFO_COLOR_FILTER_ARRANGEMENT_GRBG);
    ok = ok && PutSingleByte(&m, ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE,
                             ANDROID_SENSOR_INFO_TIMESTAMP_SOURCE_UNKNOWN);
    ok = ok && PutSingleByte(&m, ANDROID_SENSOR_INFO_LENS_SHADING_APPLIED,
                             ANDROID_SENSOR_INFO_LENS_SHADING_APPLIED_FALSE);
    ok = ok && PutSingleInt32(&m, ANDROID_SENSOR_INFO_WHITE_LEVEL, 1023);
    ok = ok && Put<int32_t>(&m, ANDROID_SENSOR_AVAILABLE_TEST_PATTERN_MODES,
                            {ANDROID_SENSOR_TEST_PATTERN_MODE_OFF});
    ok = ok && PutSingleByte(&m, ANDROID_SENSOR_READOUT_TIMESTAMP,
                             ANDROID_SENSOR_READOUT_TIMESTAMP_NOT_SUPPORTED);

    ok = ok && Put<uint8_t>(&m, ANDROID_SHADING_AVAILABLE_MODES, {ANDROID_SHADING_MODE_OFF});
    ok = ok && Put<uint8_t>(&m, ANDROID_STATISTICS_INFO_AVAILABLE_FACE_DETECT_MODES,
                            {ANDROID_STATISTICS_FACE_DETECT_MODE_OFF});
    ok = ok && PutSingleInt32(&m, ANDROID_STATISTICS_INFO_MAX_FACE_COUNT, 0);
    ok = ok && Put<uint8_t>(&m, ANDROID_STATISTICS_INFO_AVAILABLE_HOT_PIXEL_MAP_MODES,
                            {ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE_OFF});
    ok = ok && Put<uint8_t>(&m, ANDROID_STATISTICS_INFO_AVAILABLE_LENS_SHADING_MAP_MODES,
                            {ANDROID_STATISTICS_LENS_SHADING_MAP_MODE_OFF});
    ok = ok && PutSingleByte(&m, ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL,
                             ANDROID_INFO_SUPPORTED_HARDWARE_LEVEL_LIMITED);
    ok = ok && PutSingleInt32(&m, ANDROID_SYNC_MAX_LATENCY, ANDROID_SYNC_MAX_LATENCY_UNKNOWN);
    ok = ok && Put<uint8_t>(&m, ANDROID_DISTORTION_CORRECTION_AVAILABLE_MODES,
                            {ANDROID_DISTORTION_CORRECTION_MODE_OFF});

    if (!ok) {
        ALOGE("pvhk4.camera: failed to populate static camera metadata");
        return Meta();
    }

    const std::vector<int32_t> characteristicsKeys = CollectKeys(m);
    ok = ok && m.update(ANDROID_REQUEST_AVAILABLE_CHARACTERISTICS_KEYS,
                        characteristicsKeys.data(), characteristicsKeys.size()) == 0;

    const Meta preview = MakeTemplate(profile, RequestTemplate::PREVIEW);
    const std::vector<int32_t> requestKeys = CollectKeys(preview);
    ok = ok && m.update(ANDROID_REQUEST_AVAILABLE_REQUEST_KEYS, requestKeys.data(),
                        requestKeys.size()) == 0;

    CameraControls sampleControls{};
    sampleControls.exposureLines = profile.modes[0].defaultExposure;
    sampleControls.analogGain = profile.modes[0].defaultAnalogGain;
    sampleControls.digitalGain = kDefaultDigitalGainCode;
    sampleControls.exposureTimeNs =
            profile.modes[0].defaultExposure * LineTimeForMode(profile.modes[0]);
    sampleControls.sensitivityIso =
            static_cast<int32_t>(kBaseIso * static_cast<double>(sampleControls.analogGain) /
                                 kDefaultIsoCode + 0.5);
    sampleControls.frameDurationNs = profile.modes[0].nominalFrameDurationNs;
    sampleControls.aeMode = ANDROID_CONTROL_AE_MODE_ON;
    sampleControls.awbMode = ANDROID_CONTROL_AWB_MODE_AUTO;
    sampleControls.controlMode = ANDROID_CONTROL_MODE_AUTO;
    sampleControls.colorGains = {1.0f, 1.0f, 1.0f, 1.0f};
    const int32_t crop[4] = {0, 0, static_cast<int32_t>(profile.pixelArrayWidth),
                             static_cast<int32_t>(profile.pixelArrayHeight)};
    const Meta sampleResult = MakeResultMeta(profile, sampleControls, crop, 0);
    const std::vector<int32_t> resultKeys = CollectKeys(sampleResult);
    ok = ok && m.update(ANDROID_REQUEST_AVAILABLE_RESULT_KEYS, resultKeys.data(),
                        resultKeys.size()) == 0;
    if (!ok) {
        ALOGE("pvhk4.camera: failed to populate available key lists");
        return Meta();
    }
    return m;
}

std::vector<int32_t> Characteristics::CollectKeys(const Meta& metadata) {
    std::set<int32_t> keys;
    const camera_metadata_t* raw = metadata.getAndLock();
    if (raw != nullptr) {
        const size_t count = get_camera_metadata_entry_count(raw);
        for (size_t i = 0; i < count; ++i) {
            camera_metadata_ro_entry_t entry{};
            if (get_camera_metadata_ro_entry(raw, i, &entry) == 0) {
                keys.insert(static_cast<int32_t>(entry.tag));
            }
        }
    }
    metadata.unlock(raw);
    return std::vector<int32_t>(keys.begin(), keys.end());
}

Meta Characteristics::MakeTemplate(const SensorProfile& profile, RequestTemplate type) {
    Meta m(64, 1024);
    uint8_t captureIntent = ANDROID_CONTROL_CAPTURE_INTENT_PREVIEW;
    switch (type) {
        case RequestTemplate::PREVIEW:
            captureIntent = ANDROID_CONTROL_CAPTURE_INTENT_PREVIEW;
            break;
        case RequestTemplate::STILL_CAPTURE:
            captureIntent = ANDROID_CONTROL_CAPTURE_INTENT_STILL_CAPTURE;
            break;
        case RequestTemplate::VIDEO_RECORD:
            captureIntent = ANDROID_CONTROL_CAPTURE_INTENT_VIDEO_RECORD;
            break;
        case RequestTemplate::VIDEO_SNAPSHOT:
            captureIntent = ANDROID_CONTROL_CAPTURE_INTENT_VIDEO_SNAPSHOT;
            break;
        default:
            return Meta();
    }
    const SensorMode& mode = profile.modes[0];
    const int64_t lineTime = LineTimeForMode(mode);
    const int64_t defaultExposureNs = lineTime * mode.defaultExposure;
    const int32_t defaultIso = static_cast<int32_t>(
            kBaseIso * static_cast<double>(mode.defaultAnalogGain) / kDefaultIsoCode + 0.5);
    bool ok = true;

    ok = ok && PutSingleByte(&m, ANDROID_COLOR_CORRECTION_MODE,
                             ANDROID_COLOR_CORRECTION_MODE_FAST);
    ok = ok && PutSingleByte(&m, ANDROID_COLOR_CORRECTION_ABERRATION_MODE,
                             ANDROID_COLOR_CORRECTION_ABERRATION_MODE_OFF);
    ok = ok && Put<float>(&m, ANDROID_COLOR_CORRECTION_GAINS, {1.0f, 1.0f, 1.0f, 1.0f});

    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AE_ANTIBANDING_MODE,
                             ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO);
    ok = ok && PutSingleInt32(&m, ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION, 0);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AE_LOCK, ANDROID_CONTROL_AE_LOCK_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AE_MODE, ANDROID_CONTROL_AE_MODE_ON);
    // The recording template must request a fixed frame rate on LIMITED
    // devices; preview/still/video-snapshot may use the 15..30 fps range.
    const int32_t defaultMinFps =
            type == RequestTemplate::VIDEO_RECORD ? 30 : 15;
    ok = ok && Put<int32_t>(&m, ANDROID_CONTROL_AE_TARGET_FPS_RANGE,
                            {defaultMinFps, 30});
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER,
                             ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_IDLE);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AF_MODE, ANDROID_CONTROL_AF_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AF_TRIGGER, ANDROID_CONTROL_AF_TRIGGER_IDLE);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AWB_LOCK, ANDROID_CONTROL_AWB_LOCK_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AWB_MODE, ANDROID_CONTROL_AWB_MODE_AUTO);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_CAPTURE_INTENT, captureIntent);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_EFFECT_MODE, ANDROID_CONTROL_EFFECT_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_MODE, ANDROID_CONTROL_MODE_AUTO);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_SCENE_MODE,
                             ANDROID_CONTROL_SCENE_MODE_DISABLED);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_VIDEO_STABILIZATION_MODE,
                             ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_OFF);
    ok = ok && PutSingleFloat(&m, ANDROID_CONTROL_ZOOM_RATIO, 1.0f);

    ok = ok && PutSingleByte(&m, ANDROID_EDGE_MODE, ANDROID_EDGE_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_FLASH_MODE, ANDROID_FLASH_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_HOT_PIXEL_MODE, ANDROID_HOT_PIXEL_MODE_OFF);
    ok = ok && PutSingleInt32(&m, ANDROID_JPEG_ORIENTATION, 0);
    ok = ok && PutSingleByte(&m, ANDROID_JPEG_QUALITY, 90);
    ok = ok && PutSingleByte(&m, ANDROID_JPEG_THUMBNAIL_QUALITY, 85);
    ok = ok && Put<int32_t>(&m, ANDROID_JPEG_THUMBNAIL_SIZE, {0, 0});
    ok = ok && PutSingleFloat(&m, ANDROID_LENS_APERTURE, profile.aperture);
    ok = ok && PutSingleFloat(&m, ANDROID_LENS_FOCAL_LENGTH, profile.focalLengthMm);
    ok = ok && PutSingleFloat(&m, ANDROID_LENS_FOCUS_DISTANCE, 0.0f);
    ok = ok && PutSingleByte(&m, ANDROID_LENS_OPTICAL_STABILIZATION_MODE,
                             ANDROID_LENS_OPTICAL_STABILIZATION_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_NOISE_REDUCTION_MODE,
                             ANDROID_NOISE_REDUCTION_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_REQUEST_METADATA_MODE,
                             ANDROID_REQUEST_METADATA_MODE_FULL);
    ok = ok && PutSingleInt32(&m, ANDROID_REQUEST_ID, 0);
    ok = ok && Put<int32_t>(&m, ANDROID_SCALER_CROP_REGION,
                            {0, 0, static_cast<int32_t>(profile.pixelArrayWidth),
                             static_cast<int32_t>(profile.pixelArrayHeight)});
    ok = ok && PutSingleInt64(&m, ANDROID_SENSOR_EXPOSURE_TIME, defaultExposureNs);
    ok = ok && PutSingleInt64(&m, ANDROID_SENSOR_FRAME_DURATION, mode.nominalFrameDurationNs);
    ok = ok && PutSingleInt32(&m, ANDROID_SENSOR_SENSITIVITY, defaultIso);
    ok = ok && PutSingleInt32(&m, ANDROID_SENSOR_TEST_PATTERN_MODE,
                              ANDROID_SENSOR_TEST_PATTERN_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_SHADING_MODE, ANDROID_SHADING_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_STATISTICS_FACE_DETECT_MODE,
                             ANDROID_STATISTICS_FACE_DETECT_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE,
                             ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_STATISTICS_LENS_SHADING_MAP_MODE,
                             ANDROID_STATISTICS_LENS_SHADING_MAP_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_DISTORTION_CORRECTION_MODE,
                             ANDROID_DISTORTION_CORRECTION_MODE_OFF);
    if (!ok) {
        ALOGE("pvhk4.camera: failed to build default request template");
        return Meta();
    }
    return m;
}

Meta Characteristics::MakeResultMeta(const SensorProfile& profile, const CameraControls& controls,
                                     const int32_t cropRect[4], int64_t timestampNs) {
    Meta m(64, 1024);
    bool ok = true;

    ok = ok && PutSingleInt64(&m, ANDROID_SENSOR_TIMESTAMP, timestampNs);
    ok = ok && PutSingleInt64(&m, ANDROID_SENSOR_EXPOSURE_TIME, controls.exposureTimeNs);
    ok = ok && PutSingleInt32(&m, ANDROID_SENSOR_SENSITIVITY, controls.sensitivityIso);
    ok = ok && PutSingleInt64(&m, ANDROID_SENSOR_FRAME_DURATION, controls.frameDurationNs);
    ok = ok && PutSingleInt64(&m, ANDROID_SENSOR_ROLLING_SHUTTER_SKEW,
                              controls.rollingShutterSkewNs);
    ok = ok && PutSingleInt32(&m, ANDROID_SENSOR_TEST_PATTERN_MODE,
                              ANDROID_SENSOR_TEST_PATTERN_MODE_OFF);

    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AE_MODE, controls.aeMode);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AE_LOCK, controls.aeLock);
    ok = ok && PutSingleInt32(&m, ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION,
                              controls.aeExposureCompensation);
    ok = ok && Put<int32_t>(&m, ANDROID_CONTROL_AE_TARGET_FPS_RANGE,
                            {controls.aeTargetFpsRange[0], controls.aeTargetFpsRange[1]});
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER,
                             controls.aePrecaptureTrigger);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AE_STATE, controls.aeState);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AWB_MODE, controls.awbMode);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AWB_LOCK, controls.awbLock);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AWB_STATE, controls.awbState);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AF_MODE, ANDROID_CONTROL_AF_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AF_TRIGGER,
                             ANDROID_CONTROL_AF_TRIGGER_IDLE);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AF_STATE, ANDROID_CONTROL_AF_STATE_INACTIVE);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_MODE, controls.controlMode);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_SCENE_MODE,
                             ANDROID_CONTROL_SCENE_MODE_DISABLED);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_EFFECT_MODE, ANDROID_CONTROL_EFFECT_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_VIDEO_STABILIZATION_MODE,
                             ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_AE_ANTIBANDING_MODE,
                             ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO);
    ok = ok && PutSingleByte(&m, ANDROID_CONTROL_CAPTURE_INTENT,
                             controls.captureIntent);
    ok = ok && PutSingleFloat(&m, ANDROID_CONTROL_ZOOM_RATIO, controls.zoomRatio);

    ok = ok && PutSingleByte(&m, ANDROID_FLASH_MODE, ANDROID_FLASH_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_FLASH_STATE, ANDROID_FLASH_STATE_UNAVAILABLE);
    ok = ok && PutSingleFloat(&m, ANDROID_LENS_APERTURE, profile.aperture);
    ok = ok && PutSingleFloat(&m, ANDROID_LENS_FOCAL_LENGTH, profile.focalLengthMm);
    ok = ok && PutSingleFloat(&m, ANDROID_LENS_FOCUS_DISTANCE, 0.0f);
    ok = ok && Put<float>(&m, ANDROID_LENS_FOCUS_RANGE, {0.0f, 0.0f});
    ok = ok && PutSingleByte(&m, ANDROID_LENS_OPTICAL_STABILIZATION_MODE,
                             ANDROID_LENS_OPTICAL_STABILIZATION_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_LENS_STATE, ANDROID_LENS_STATE_STATIONARY);

    ok = ok && PutSingleByte(&m, ANDROID_COLOR_CORRECTION_MODE,
                             ANDROID_COLOR_CORRECTION_MODE_FAST);
    ok = ok && PutSingleByte(&m, ANDROID_COLOR_CORRECTION_ABERRATION_MODE,
                             ANDROID_COLOR_CORRECTION_ABERRATION_MODE_OFF);
    ok = ok && Put<float>(&m, ANDROID_COLOR_CORRECTION_GAINS,
                          {controls.colorGains[0], controls.colorGains[1],
                           controls.colorGains[2], controls.colorGains[3]});
    const camera_metadata_rational_t identityTransform[9] = {
            {1, 1}, {0, 1}, {0, 1},
            {0, 1}, {1, 1}, {0, 1},
            {0, 1}, {0, 1}, {1, 1}};
    ok = ok && m.update(ANDROID_COLOR_CORRECTION_TRANSFORM, identityTransform, 9) == 0;
    ok = ok && PutSingleByte(&m, ANDROID_STATISTICS_FACE_DETECT_MODE,
                             ANDROID_STATISTICS_FACE_DETECT_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE,
                             ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_STATISTICS_LENS_SHADING_MAP_MODE,
                             ANDROID_STATISTICS_LENS_SHADING_MAP_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_STATISTICS_SCENE_FLICKER,
                             ANDROID_STATISTICS_SCENE_FLICKER_NONE);

    const int32_t metadataCrop[] = {cropRect[0], cropRect[1], cropRect[2] - cropRect[0],
                                    cropRect[3] - cropRect[1]};
    ok = ok && m.update(ANDROID_SCALER_CROP_REGION, metadataCrop, 4) == 0;
    ok = ok && PutSingleByte(&m, ANDROID_REQUEST_PIPELINE_DEPTH, 3);
    ok = ok && PutSingleInt32(&m, ANDROID_REQUEST_ID, controls.requestId);

    ok = ok && PutSingleByte(&m, ANDROID_EDGE_MODE, ANDROID_EDGE_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_NOISE_REDUCTION_MODE,
                             ANDROID_NOISE_REDUCTION_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_HOT_PIXEL_MODE, ANDROID_HOT_PIXEL_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_SHADING_MODE, ANDROID_SHADING_MODE_OFF);
    ok = ok && PutSingleByte(&m, ANDROID_DISTORTION_CORRECTION_MODE,
                             ANDROID_DISTORTION_CORRECTION_MODE_OFF);
    if (!ok) {
        ALOGE("pvhk4.camera: failed to build result metadata");
        return Meta();
    }
    return m;
}

bool Characteristics::serializeStatic(WireMeta* out) const {
    return valid_ && SerializeMetadata(metadata_, out);
}

bool Characteristics::buildDefaultRequest(RequestTemplate type, Meta* out, std::string* error) const {
    if (out == nullptr) {
        if (error != nullptr) {
            *error = "null template output";
        }
        return false;
    }
    switch (type) {
        case RequestTemplate::PREVIEW:
        case RequestTemplate::STILL_CAPTURE:
        case RequestTemplate::VIDEO_RECORD:
        case RequestTemplate::VIDEO_SNAPSHOT:
            break;
        case RequestTemplate::ZERO_SHUTTER_LAG:
        case RequestTemplate::MANUAL:
        default:
            if (error != nullptr) {
                *error = "unsupported request template";
            }
            return false;
    }
    *out = MakeTemplate(profile_, type);
    if (out->isEmpty()) {
        if (error != nullptr) {
            *error = "failed to build request template";
        }
        return false;
    }
    return true;
}

bool Characteristics::parseRequestSettings(const Meta& settings, ControlInputs* out,
                                           std::string* error) const {
    auto fail = [&](const char* message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    if (out == nullptr) {
        return fail("null control output");
    }
    *out = ControlInputs{};
    auto find = [&](uint32_t tag, camera_metadata_ro_entry* entry) -> bool {
        *entry = settings.find(tag);
        return entry->count != 0;
    };
    auto getByte = [&](uint32_t tag, uint8_t* value) -> bool {
        camera_metadata_ro_entry e{};
        if (!find(tag, &e)) {
            return true;
        }
        if (e.type != TYPE_BYTE || e.count != 1) {
            return false;
        }
        *value = e.data.u8[0];
        return true;
    };
    auto getInt32 = [&](uint32_t tag, int32_t* value) -> bool {
        camera_metadata_ro_entry e{};
        if (!find(tag, &e)) {
            return true;
        }
        if (e.type != TYPE_INT32 || e.count != 1) {
            return false;
        }
        *value = e.data.i32[0];
        return true;
    };
    auto getInt64 = [&](uint32_t tag, int64_t* value) -> bool {
        camera_metadata_ro_entry e{};
        if (!find(tag, &e)) {
            return true;
        }
        if (e.type != TYPE_INT64 || e.count != 1) {
            return false;
        }
        *value = e.data.i64[0];
        return true;
    };

    if (!getByte(ANDROID_CONTROL_MODE, &out->controlMode) ||
        !getByte(ANDROID_CONTROL_AE_MODE, &out->aeMode) ||
        !getByte(ANDROID_CONTROL_AWB_MODE, &out->awbMode) ||
        !getByte(ANDROID_CONTROL_AF_MODE, &out->afMode) ||
        !getByte(ANDROID_CONTROL_AE_LOCK, &out->aeLock) ||
        !getByte(ANDROID_CONTROL_AWB_LOCK, &out->awbLock) ||
        !getByte(ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER, &out->aePrecaptureTrigger) ||
        !getByte(ANDROID_CONTROL_AF_TRIGGER, &out->afTrigger) ||
        !getByte(ANDROID_CONTROL_CAPTURE_INTENT, &out->captureIntent) ||
        !getInt32(ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION, &out->aeExposureCompensation)) {
        return fail("malformed control metadata");
    }
    // This first implementation is auto-exposure only; do not advertise
    // CONTROL_MODE_OFF / AE_MODE_OFF without per-frame manual sensor support.
    if (out->controlMode != ANDROID_CONTROL_MODE_AUTO ||
        out->aeMode != ANDROID_CONTROL_AE_MODE_ON ||
        (out->awbMode != ANDROID_CONTROL_AWB_MODE_OFF &&
         out->awbMode != ANDROID_CONTROL_AWB_MODE_AUTO) ||
        out->afMode != ANDROID_CONTROL_AF_MODE_OFF || out->aeLock > 1 || out->awbLock > 1 ||
        out->aePrecaptureTrigger > ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_CANCEL ||
        out->afTrigger > ANDROID_CONTROL_AF_TRIGGER_CANCEL) {
        return fail("unsupported control mode");
    }
    out->aeExposureCompensation = std::clamp(out->aeExposureCompensation, -6, 6);

    int64_t exposureNs = 0;
    int32_t sensitivity = 0;
    int64_t frameDurationNs = 0;
    if (!getInt64(ANDROID_SENSOR_EXPOSURE_TIME, &exposureNs) ||
        !getInt32(ANDROID_SENSOR_SENSITIVITY, &sensitivity) ||
        !getInt64(ANDROID_SENSOR_FRAME_DURATION, &frameDurationNs)) {
        return fail("malformed sensor control metadata");
    }
    if (exposureNs < 0 || sensitivity < 0 || frameDurationNs < 0) {
        return fail("negative sensor control");
    }
    if (exposureNs > 0) {
        out->hasExposureTime = true;
        out->requestedExposureTimeNs = exposureNs;
    }
    if (sensitivity > 0) {
        out->hasSensitivity = true;
        out->requestedSensitivity = sensitivity;
    }
    if (frameDurationNs > 0) {
        out->hasFrameDuration = true;
        out->requestedFrameDurationNs = frameDurationNs;
    }

    camera_metadata_ro_entry gains{};
    if (find(ANDROID_COLOR_CORRECTION_GAINS, &gains)) {
        if (gains.type != TYPE_FLOAT || gains.count != 4) {
            return fail("malformed color correction gains");
        }
        for (size_t i = 0; i < 4; ++i) {
            if (!std::isfinite(gains.data.f[i]) || gains.data.f[i] <= 0.0f) {
                return fail("invalid color correction gain");
            }
            out->requestedColorGains[i] = gains.data.f[i];
        }
        out->hasColorGains = true;
    }

    int32_t orientation = 0;
    if (!getInt32(ANDROID_JPEG_ORIENTATION, &orientation)) {
        return fail("malformed JPEG orientation");
    }
    if (orientation % 90 != 0) {
        return fail("JPEG orientation must be a multiple of 90");
    }
    orientation = ((orientation % 360) + 360) % 360;
    out->jpegOrientation = orientation;

    if (!getByte(ANDROID_JPEG_QUALITY, &out->jpegQuality) ||
        !getByte(ANDROID_JPEG_THUMBNAIL_QUALITY, &out->jpegThumbnailQuality)) {
        return fail("malformed JPEG quality");
    }
    out->jpegQuality = static_cast<uint8_t>(std::clamp<int>(out->jpegQuality, 1, 100));
    out->jpegThumbnailQuality =
            static_cast<uint8_t>(std::clamp<int>(out->jpegThumbnailQuality, 1, 100));

    camera_metadata_ro_entry thumb{};
    if (find(ANDROID_JPEG_THUMBNAIL_SIZE, &thumb)) {
        if (thumb.type != TYPE_INT32 || thumb.count != 2) {
            return fail("malformed JPEG thumbnail size");
        }
        if (thumb.data.i32[0] < 0 || thumb.data.i32[1] < 0) {
            return fail("negative JPEG thumbnail size");
        }
        out->jpegThumbnailWidth = std::min(640, thumb.data.i32[0]);
        out->jpegThumbnailHeight = std::min(480, thumb.data.i32[1]);
        if (out->jpegThumbnailWidth > 0) {
            out->jpegThumbnailWidth &= ~1;
        }
        if (out->jpegThumbnailHeight > 0) {
            out->jpegThumbnailHeight &= ~1;
        }
        if (out->jpegThumbnailWidth == 0 || out->jpegThumbnailHeight == 0) {
            out->jpegThumbnailWidth = out->jpegThumbnailHeight = 0;
        }
    }

    int32_t requestId = 0;
    if (!getInt32(ANDROID_REQUEST_ID, &requestId)) {
        return fail("malformed request id");
    }
    camera_metadata_ro_entry idEntry = settings.find(ANDROID_REQUEST_ID);
    if (idEntry.count != 0) {
        out->hasRequestId = true;
        out->requestId = requestId;
    }

    out->cropLeft = 0;
    out->cropTop = 0;
    out->cropRight = static_cast<int32_t>(profile_.pixelArrayWidth);
    out->cropBottom = static_cast<int32_t>(profile_.pixelArrayHeight);
    camera_metadata_ro_entry crop{};
    if (find(ANDROID_SCALER_CROP_REGION, &crop)) {
        if (crop.type != TYPE_INT32 || crop.count != 4) {
            return fail("malformed crop region");
        }
        const int32_t activeW = static_cast<int32_t>(profile_.pixelArrayWidth);
        const int32_t activeH = static_cast<int32_t>(profile_.pixelArrayHeight);
        const int32_t width = crop.data.i32[2];
        const int32_t height = crop.data.i32[3];
        if (width <= 0 || height <= 0) {
            return fail("empty crop region");
        }
        const int32_t left = std::clamp(crop.data.i32[0], 0, activeW - 2);
        const int32_t top = std::clamp(crop.data.i32[1], 0, activeH - 2);
        out->cropLeft = left;
        out->cropTop = top;
        out->cropRight = left + std::clamp(width, 2, activeW - left);
        out->cropBottom = top + std::clamp(height, 2, activeH - top);
    }

    // Validate the optional keys that are advertised but implemented as fixed
    // modes. Unknown tags are intentionally ignored per Camera HAL contract.
    camera_metadata_ro_entry fps{};
    if (find(ANDROID_CONTROL_AE_TARGET_FPS_RANGE, &fps)) {
        if (fps.type != TYPE_INT32 || fps.count != 2 || fps.data.i32[0] > fps.data.i32[1] ||
            fps.data.i32[0] < 15 || fps.data.i32[1] != 30) {
            return fail("unsupported AE target FPS range");
        }
        out->aeTargetFpsMin = fps.data.i32[0];
        out->aeTargetFpsMax = fps.data.i32[1];
    }
    camera_metadata_ro_entry zoom{};
    if (find(ANDROID_CONTROL_ZOOM_RATIO, &zoom)) {
        if (zoom.type != TYPE_FLOAT || zoom.count != 1 || !std::isfinite(zoom.data.f[0]) ||
            std::fabs(zoom.data.f[0] - 1.0f) > 1e-4f) {
            return fail("unsupported zoom ratio");
        }
        out->zoomRatio = 1.0f;
    }
    auto checkOptionalEnum = [&](uint32_t tag, std::initializer_list<uint8_t> allowed,
                                 const char* message) -> bool {
        camera_metadata_ro_entry e = settings.find(tag);
        if (e.count == 0) {
            return true;
        }
        if (e.type != TYPE_BYTE || e.count != 1) {
            return fail("malformed enum metadata");
        }
        for (const uint8_t v : allowed) {
            if (e.data.u8[0] == v) {
                return true;
            }
        }
        return fail(message);
    };
    if (!checkOptionalEnum(ANDROID_CONTROL_AE_ANTIBANDING_MODE,
                           {ANDROID_CONTROL_AE_ANTIBANDING_MODE_OFF,
                            ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO},
                           "unsupported AE antibanding mode") ||
        !checkOptionalEnum(ANDROID_CONTROL_SCENE_MODE,
                           {ANDROID_CONTROL_SCENE_MODE_DISABLED},
                           "scene modes are unsupported") ||
        !checkOptionalEnum(ANDROID_CONTROL_EFFECT_MODE, {ANDROID_CONTROL_EFFECT_MODE_OFF},
                           "effects are unsupported") ||
        !checkOptionalEnum(ANDROID_CONTROL_VIDEO_STABILIZATION_MODE,
                           {ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_OFF},
                           "video stabilization is unsupported") ||
        !checkOptionalEnum(ANDROID_CONTROL_ENABLE_ZSL, {ANDROID_CONTROL_ENABLE_ZSL_FALSE},
                           "ZSL is unsupported") ||
        !checkOptionalEnum(ANDROID_FLASH_MODE, {ANDROID_FLASH_MODE_OFF},
                           "flash is unsupported") ||
        !checkOptionalEnum(ANDROID_COLOR_CORRECTION_MODE,
                           {ANDROID_COLOR_CORRECTION_MODE_FAST},
                           "unsupported color correction mode") ||
        !checkOptionalEnum(ANDROID_COLOR_CORRECTION_ABERRATION_MODE,
                           {ANDROID_COLOR_CORRECTION_ABERRATION_MODE_OFF},
                           "color aberration mode is unsupported") ||
        !checkOptionalEnum(ANDROID_EDGE_MODE, {ANDROID_EDGE_MODE_OFF},
                           "edge enhancement is unsupported") ||
        !checkOptionalEnum(ANDROID_NOISE_REDUCTION_MODE, {ANDROID_NOISE_REDUCTION_MODE_OFF},
                           "noise reduction is unsupported") ||
        !checkOptionalEnum(ANDROID_HOT_PIXEL_MODE, {ANDROID_HOT_PIXEL_MODE_OFF},
                           "hot pixel correction is unsupported") ||
        !checkOptionalEnum(ANDROID_SHADING_MODE, {ANDROID_SHADING_MODE_OFF},
                           "lens shading correction is unsupported") ||
        !checkOptionalEnum(ANDROID_DISTORTION_CORRECTION_MODE,
                           {ANDROID_DISTORTION_CORRECTION_MODE_OFF},
                           "distortion correction is unsupported") ||
        !checkOptionalEnum(ANDROID_STATISTICS_FACE_DETECT_MODE,
                           {ANDROID_STATISTICS_FACE_DETECT_MODE_OFF},
                           "face detection is unsupported") ||
        !checkOptionalEnum(ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE,
                           {ANDROID_STATISTICS_HOT_PIXEL_MAP_MODE_OFF},
                           "hot pixel maps are unsupported") ||
        !checkOptionalEnum(ANDROID_STATISTICS_LENS_SHADING_MAP_MODE,
                           {ANDROID_STATISTICS_LENS_SHADING_MAP_MODE_OFF},
                           "lens shading maps are unsupported") ||
        !checkOptionalEnum(ANDROID_SCALER_ROTATE_AND_CROP,
                           {ANDROID_SCALER_ROTATE_AND_CROP_NONE},
                           "rotate and crop is unsupported") ||
        !checkOptionalEnum(ANDROID_CONTROL_AUTOFRAMING,
                           {ANDROID_CONTROL_AUTOFRAMING_OFF},
                           "auto-framing is unsupported") ||
        !checkOptionalEnum(ANDROID_CONTROL_SETTINGS_OVERRIDE,
                           {ANDROID_CONTROL_SETTINGS_OVERRIDE_OFF},
                           "settings override is unsupported")) {
        return false;
    }
    camera_metadata_ro_entry testPattern = settings.find(ANDROID_SENSOR_TEST_PATTERN_MODE);
    if (testPattern.count != 0 &&
        (testPattern.type != TYPE_INT32 || testPattern.count != 1 ||
         testPattern.data.i32[0] != ANDROID_SENSOR_TEST_PATTERN_MODE_OFF)) {
        return fail("sensor test pattern is unsupported");
    }
    return true;
}

bool Characteristics::makeResultMetadata(const CameraControls& controls, const int32_t cropRect[4],
                                         int64_t timestampNs, WireMeta* out) const {
    if (out == nullptr) {
        return false;
    }
    Meta result = MakeResultMeta(profile_, controls, cropRect, timestampNs);
    return !result.isEmpty() && SerializeMetadata(result, out);
}

Status Characteristics::getSessionCharacteristics(const StreamConfiguration& config, WireMeta* out,
                                                  std::string* error) const {
    if (out == nullptr) {
        if (error != nullptr) {
            *error = "null session characteristics output";
        }
        return Status::ILLEGAL_ARGUMENT;
    }
    StreamPlan plan;
    const Status status = StreamPlan::build(profile_, config, /*forConfigure=*/false,
                                            /*withSessionSettings=*/true, &plan, error);
    if (status != Status::OK) {
        return status;
    }
    Meta m(8, 64);
    bool ok = Put<float>(&m, ANDROID_CONTROL_ZOOM_RATIO_RANGE, {1.0f, 1.0f}) &&
              PutSingleFloat(&m, ANDROID_SCALER_AVAILABLE_MAX_DIGITAL_ZOOM, 1.0f);
    if (!ok || !SerializeMetadata(m, out)) {
        if (error != nullptr) {
            *error = "failed to build session characteristics";
        }
        return Status::INTERNAL_ERROR;
    }
    return Status::OK;
}

}  // namespace pvhk4
