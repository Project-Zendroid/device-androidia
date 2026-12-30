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

#include "StreamPlan.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <set>
#include <utility>
#include <system/camera_metadata.h>
#include <system/graphics-base-v1.0.h>

#include <aidl/android/hardware/camera/device/CameraBlob.h>
#include <aidl/android/hardware/camera/device/Stream.h>
#include <aidl/android/hardware/camera/device/StreamConfigurationMode.h>
#include <aidl/android/hardware/camera/device/StreamRotation.h>
#include <aidl/android/hardware/camera/device/StreamType.h>
#include <aidl/android/hardware/camera/metadata/RequestAvailableDynamicRangeProfilesMap.h>
#include <aidl/android/hardware/camera/metadata/ScalerAvailableStreamUseCases.h>
#include <aidl/android/hardware/camera/metadata/SensorPixelMode.h>

#include "MetadataUtils.h"

namespace pvhk4 {
namespace {

using ::aidl::android::hardware::camera::device::Stream;
using ::aidl::android::hardware::camera::device::StreamConfigurationMode;
using ::aidl::android::hardware::camera::device::StreamRotation;
using ::aidl::android::hardware::camera::device::StreamType;
using ::aidl::android::hardware::camera::metadata::RequestAvailableDynamicRangeProfilesMap;
using ::aidl::android::hardware::camera::metadata::ScalerAvailableStreamUseCases;
using ::aidl::android::hardware::camera::metadata::SensorPixelMode;

constexpr int32_t kMaxBuffersPerStream = 3;
constexpr int32_t kMaxOutputStreams = 3;
constexpr int32_t kMaxYuvStreams = 2;
constexpr int32_t kMaxBlobStreams = 1;
constexpr int32_t kMaxJpegSize = 16 * 1024 * 1024;

int64_t FrameDurationForPixels(const SensorProfile& profile, int32_t width, int32_t height) {
    // Desktop-mode CPU ISP measurements on pvhk4: the binned small mode
    // sustains the sensor cadence (~30 fps), while the full-resolution mode
    // sustains ~15 fps. Keep the advertised durations conservative enough for
    // CameraService stream selection and JPEG still capture.
    const SensorMode& small = profile.modes[0];
    if (width <= static_cast<int32_t>(small.width) &&
        height <= static_cast<int32_t>(small.height)) {
        return 33333333;
    }
    return 66666667;
}

int64_t StallDurationForPixels(int64_t pixels) {
    if (pixels <= 1600LL * 1200) {
        return 500000000;
    }
    if (pixels <= 1928LL * 1208) {
        return 600000000;
    }
    return 1000000000;
}

std::vector<SupportedOutputSize> BuildSupportedSizes(const SensorProfile& profile) {
    static const std::pair<int32_t, int32_t> kCommonSizes[] = {
            {320, 240},   {640, 360},   {640, 480},   {800, 600},   {1024, 768},
            {1280, 720},  {1280, 960},  {1600, 1200}, {1920, 1080}, {1920, 1200},
    };
    std::vector<std::pair<int32_t, int32_t>> sizes(std::begin(kCommonSizes),
                                                   std::end(kCommonSizes));
    if (profile.id == kRearSensor.id) {
        sizes.emplace_back(1640, 1232);
        sizes.emplace_back(3264, 2448);
        sizes.emplace_back(3280, 2464);
    } else {
        sizes.emplace_back(1928, 1208);
        sizes.emplace_back(3856, 2416);
    }
    std::vector<SupportedOutputSize> result;
    result.reserve(sizes.size());
    for (const auto& [w, h] : sizes) {
        if (static_cast<uint32_t>(w) > profile.pixelArrayWidth ||
            static_cast<uint32_t>(h) > profile.pixelArrayHeight) {
            continue;
        }
        const int64_t pixels = static_cast<int64_t>(w) * h;
        result.push_back(SupportedOutputSize{
                .width = w,
                .height = h,
                .minFrameDurationNs = FrameDurationForPixels(profile, w, h),
                .stallDurationNs = StallDurationForPixels(pixels),
        });
    }
    return result;
}

const SupportedOutputSize* FindSize(const std::vector<SupportedOutputSize>& sizes, int32_t width,
                                    int32_t height) {
    for (const auto& size : sizes) {
        if (size.width == width && size.height == height) {
            return &size;
        }
    }
    return nullptr;
}

Dataspace canonicalDataSpace(Dataspace dataSpace) {
    // Codec surface producers can still send the legacy HAL dataspace values.
    switch (static_cast<int32_t>(dataSpace)) {
        case HAL_DATASPACE_JFIF:
            return Dataspace::JFIF;
        case HAL_DATASPACE_BT601_625:
            return Dataspace::BT601_625;
        case HAL_DATASPACE_BT601_525:
            return Dataspace::BT601_525;
        case HAL_DATASPACE_BT709:
            return Dataspace::BT709;
        default:
            return dataSpace;
    }
}

bool IsAllowedYuvDataSpace(Dataspace dataSpace) {
    return dataSpace == Dataspace::UNKNOWN || dataSpace == Dataspace::JFIF ||
           dataSpace == Dataspace::BT601_625 || dataSpace == Dataspace::BT601_525 ||
           dataSpace == Dataspace::BT709 || dataSpace == Dataspace::BT709_FULL_RANGE;
}

}  // namespace

const std::vector<SupportedOutputSize>& StreamPlan::supportedSizes(const SensorProfile& profile) {
    static const std::vector<SupportedOutputSize> rear = BuildSupportedSizes(kRearSensor);
    static const std::vector<SupportedOutputSize> front = BuildSupportedSizes(kFrontSensor);
    return profile.id == kRearSensor.id ? rear : front;
}

bool StreamPlan::findSupportedSize(const SensorProfile& profile, int32_t width, int32_t height,
                                   SupportedOutputSize* out) {
    const auto& sizes = supportedSizes(profile);
    const SupportedOutputSize* found = FindSize(sizes, width, height);
    if (found == nullptr) {
        return false;
    }
    if (out != nullptr) {
        *out = *found;
    }
    return true;
}

bool StreamPlan::validateUsage(uint64_t usage, bool isBlob, std::string* error) {
    (void)isBlob;
    const uint64_t cpuMask = static_cast<uint64_t>(BufferUsage::CPU_READ_MASK) |
                             static_cast<uint64_t>(BufferUsage::CPU_WRITE_MASK);
    // BLOB streams are CPU written; CameraService/VTS may still attach the
    // generic HW composer consumer usage when probing every advertised stream.
    // Accept the full set of known camera/composer/graphics usage flags for
    // both YUV and BLOB outputs and reject only unknown bits.
    const uint64_t allowed =
            cpuMask | static_cast<uint64_t>(BufferUsage::GPU_TEXTURE) |
            static_cast<uint64_t>(BufferUsage::GPU_RENDER_TARGET) |
            static_cast<uint64_t>(BufferUsage::COMPOSER_OVERLAY) |
            static_cast<uint64_t>(BufferUsage::COMPOSER_CLIENT_TARGET) |
            static_cast<uint64_t>(BufferUsage::COMPOSER_CURSOR) |
            static_cast<uint64_t>(BufferUsage::VIDEO_ENCODER) |
            static_cast<uint64_t>(BufferUsage::CAMERA_OUTPUT) |
            static_cast<uint64_t>(BufferUsage::HW_IMAGE_ENCODER) |
            static_cast<uint64_t>(BufferUsage::GPU_DATA_BUFFER) |
            static_cast<uint64_t>(BufferUsage::GPU_CUBE_MAP) |
            static_cast<uint64_t>(BufferUsage::GPU_MIPMAP_COMPLETE);
    if ((usage & ~allowed) != 0) {
        if (error != nullptr) {
            *error = "unsupported consumer buffer usage 0x" + std::to_string(usage);
        }
        return false;
    }
    return true;
}

bool StreamPlan::validateDataSpace(Dataspace dataSpace, bool isBlob, std::string* error) {
    dataSpace = canonicalDataSpace(dataSpace);
    if (isBlob) {
        if (dataSpace != Dataspace::JFIF) {
            if (error != nullptr) {
                *error = "JPEG BLOB stream must use Dataspace::JFIF";
            }
            return false;
        }
        return true;
    }
    if (!IsAllowedYuvDataSpace(dataSpace)) {
        if (error != nullptr) {
            *error = "unsupported YUV/PRIVATE dataspace";
        }
        return false;
    }
    return true;
}

Status StreamPlan::validateSessionParams(const StreamConfiguration& config, std::string* error) {
    if (config.sessionParams.metadata.empty()) {
        return Status::OK;
    }
    Meta meta;
    if (!ParseMetadata(config.sessionParams, &meta, /*allowEmpty=*/true, error)) {
        return Status::ILLEGAL_ARGUMENT;
    }
    const camera_metadata_t* raw = meta.getAndLock();
    if (raw == nullptr) {
        return Status::OK;
    }
    bool ok = true;
    const auto fail = [&](const char* message) {
        ok = false;
        if (error != nullptr) {
            *error = message;
        }
    };
    const auto checkByte = [&](const camera_metadata_ro_entry& entry, uint8_t expected) -> bool {
        return entry.type == TYPE_BYTE && entry.count == 1 && entry.data.u8[0] == expected;
    };
    const size_t entries = get_camera_metadata_entry_count(raw);
    for (size_t i = 0; i < entries && ok; ++i) {
        camera_metadata_ro_entry_t entry{};
        if (get_camera_metadata_ro_entry(raw, i, &entry) != 0) {
            fail("malformed session parameter");
            break;
        }
        switch (entry.tag) {
            case ANDROID_CONTROL_AE_TARGET_FPS_RANGE:
                if (entry.type != TYPE_INT32 || entry.count != 2 ||
                    entry.data.i32[0] < 15 || entry.data.i32[0] > entry.data.i32[1] ||
                    entry.data.i32[1] != 30) {
                    fail("unsupported AE target FPS range");
                }
                break;
            case ANDROID_CONTROL_VIDEO_STABILIZATION_MODE:
                if (!checkByte(entry, ANDROID_CONTROL_VIDEO_STABILIZATION_MODE_OFF)) {
                    fail("video stabilization is unsupported");
                }
                break;
            case ANDROID_CONTROL_AE_MODE:
                if (!checkByte(entry, ANDROID_CONTROL_AE_MODE_ON)) {
                    fail("manual AE mode is unsupported");
                }
                break;
            case ANDROID_CONTROL_AWB_MODE:
                if (entry.type != TYPE_BYTE || entry.count != 1 ||
                    (entry.data.u8[0] != ANDROID_CONTROL_AWB_MODE_OFF &&
                     entry.data.u8[0] != ANDROID_CONTROL_AWB_MODE_AUTO)) {
                    fail("unsupported AWB mode");
                }
                break;
            case ANDROID_CONTROL_MODE:
                if (!checkByte(entry, ANDROID_CONTROL_MODE_AUTO)) {
                    fail("manual control mode is unsupported");
                }
                break;
            case ANDROID_CONTROL_AF_MODE:
                if (!checkByte(entry, ANDROID_CONTROL_AF_MODE_OFF)) {
                    fail("autofocus is unsupported");
                }
                break;
            case ANDROID_CONTROL_AE_LOCK:
            case ANDROID_CONTROL_AWB_LOCK:
                if (entry.type != TYPE_BYTE || entry.count != 1 || entry.data.u8[0] > 1) {
                    fail("malformed 3A lock");
                }
                break;
            case ANDROID_CONTROL_AE_EXPOSURE_COMPENSATION:
                if (entry.type != TYPE_INT32 || entry.count != 1 || entry.data.i32[0] < -6 ||
                    entry.data.i32[0] > 6) {
                    fail("unsupported exposure compensation");
                }
                break;
            case ANDROID_CONTROL_ZOOM_RATIO:
                if (entry.type != TYPE_FLOAT || entry.count != 1 ||
                    !std::isfinite(entry.data.f[0]) || std::fabs(entry.data.f[0] - 1.0f) > 1e-4f) {
                    fail("unsupported zoom ratio");
                }
                break;
            case ANDROID_SENSOR_PIXEL_MODE:
                if (!checkByte(entry, ANDROID_SENSOR_PIXEL_MODE_DEFAULT)) {
                    fail("maximum-resolution sensor pixel mode is unsupported");
                }
                break;
            case ANDROID_CONTROL_CAPTURE_INTENT:
                if (entry.type != TYPE_BYTE || entry.count != 1 || entry.data.u8[0] > 7) {
                    fail("malformed capture intent");
                }
                break;
            case ANDROID_CONTROL_AE_ANTIBANDING_MODE:
                if (entry.type != TYPE_BYTE || entry.count != 1 ||
                    (entry.data.u8[0] != ANDROID_CONTROL_AE_ANTIBANDING_MODE_OFF &&
                     entry.data.u8[0] != ANDROID_CONTROL_AE_ANTIBANDING_MODE_AUTO)) {
                    fail("unsupported antibanding mode");
                }
                break;
            case ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER:
                if (entry.type != TYPE_BYTE || entry.count != 1 ||
                    entry.data.u8[0] > ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_CANCEL) {
                    fail("malformed precapture trigger");
                }
                break;
            case ANDROID_CONTROL_ENABLE_ZSL:
                if (!checkByte(entry, ANDROID_CONTROL_ENABLE_ZSL_FALSE)) {
                    fail("ZSL is unsupported");
                }
                break;
            case ANDROID_CONTROL_EFFECT_MODE:
                if (!checkByte(entry, ANDROID_CONTROL_EFFECT_MODE_OFF)) {
                    fail("effects are unsupported");
                }
                break;
            case ANDROID_CONTROL_SCENE_MODE:
                if (!checkByte(entry, ANDROID_CONTROL_SCENE_MODE_DISABLED)) {
                    fail("scene modes are unsupported");
                }
                break;
            case ANDROID_NOISE_REDUCTION_MODE:
                if (!checkByte(entry, ANDROID_NOISE_REDUCTION_MODE_OFF)) {
                    fail("noise reduction is unsupported");
                }
                break;
            case ANDROID_EDGE_MODE:
                if (!checkByte(entry, ANDROID_EDGE_MODE_OFF)) {
                    fail("edge enhancement is unsupported");
                }
                break;
            case ANDROID_SHADING_MODE:
                if (!checkByte(entry, ANDROID_SHADING_MODE_OFF)) {
                    fail("lens shading correction is unsupported");
                }
                break;
            case ANDROID_COLOR_CORRECTION_MODE:
                if (!checkByte(entry, ANDROID_COLOR_CORRECTION_MODE_FAST)) {
                    fail("unsupported color correction mode");
                }
                break;
            case ANDROID_COLOR_CORRECTION_ABERRATION_MODE:
                if (!checkByte(entry, ANDROID_COLOR_CORRECTION_ABERRATION_MODE_OFF)) {
                    fail("color correction aberration mode is unsupported");
                }
                break;
            case ANDROID_FLASH_MODE:
                if (!checkByte(entry, ANDROID_FLASH_MODE_OFF)) {
                    fail("flash is unsupported");
                }
                break;
            case ANDROID_SENSOR_TEST_PATTERN_MODE:
                if (entry.type != TYPE_INT32 || entry.count != 1 ||
                    entry.data.i32[0] != ANDROID_SENSOR_TEST_PATTERN_MODE_OFF) {
                    fail("sensor test pattern is unsupported");
                }
                break;
            case ANDROID_SCALER_ROTATE_AND_CROP:
                if (!checkByte(entry, ANDROID_SCALER_ROTATE_AND_CROP_NONE)) {
                    fail("rotate and crop is unsupported");
                }
                break;
            case ANDROID_CONTROL_AUTOFRAMING:
                if (!checkByte(entry, ANDROID_CONTROL_AUTOFRAMING_OFF)) {
                    fail("autoframing is unsupported");
                }
                break;
            case ANDROID_CONTROL_SETTINGS_OVERRIDE:
                if (!checkByte(entry, ANDROID_CONTROL_SETTINGS_OVERRIDE_OFF)) {
                    fail("settings override is unsupported");
                }
                break;
            case ANDROID_DISTORTION_CORRECTION_MODE:
                if (!checkByte(entry, ANDROID_DISTORTION_CORRECTION_MODE_OFF)) {
                    fail("distortion correction is unsupported");
                }
                break;
            default:
                // Full default request templates may be passed as session
                // parameters by VTS/provider clients. Normal per-request keys
                // that do not change the stream configuration are ignored here
                // and validated by Characteristics::parseRequestSettings.
                break;
        }
    }
    meta.unlock(raw);
    return ok ? Status::OK : Status::ILLEGAL_ARGUMENT;
}
Status StreamPlan::build(const SensorProfile& profile, const StreamConfiguration& config,
                         bool forConfigure, bool withSessionSettings, StreamPlan* out,
                         std::string* error) {
    auto fail = [&](const char* message) {
        if (error != nullptr) {
            *error = message;
        }
        return Status::ILLEGAL_ARGUMENT;
    };
    if (out == nullptr) {
        return fail("null StreamPlan output");
    }
    *out = StreamPlan{};
    out->profile = &profile;
    out->maxJpegSize = kMaxJpegSize;

    if (config.operationMode != StreamConfigurationMode::NORMAL_MODE) {
        return fail("only NORMAL_MODE stream configurations are supported");
    }
    if (config.streams.empty()) {
        return fail("stream configuration has no output streams");
    }
    if (config.streams.size() > static_cast<size_t>(kMaxOutputStreams)) {
        return fail("too many output streams");
    }
    if (config.multiResolutionInputImage) {
        return fail("multi-resolution input is unsupported");
    }
    if (withSessionSettings) {
        const Status s = validateSessionParams(config, error);
        if (s != Status::OK) {
            return s;
        }
    }

    std::set<int32_t> seenIds;
    int32_t yuvCount = 0;
    int32_t blobCount = 0;
    int32_t maxWidth = 0;
    int32_t maxHeight = 0;
    bool explicitColor = false;
    StreamColorConfig color{};

    for (const Stream& stream : config.streams) {
        if (stream.streamType != StreamType::OUTPUT) {
            return fail("input/reprocessing streams are unsupported");
        }
        if (forConfigure) {
            if (stream.id < 0) {
                return fail("negative stream id");
            }
            if (!seenIds.insert(stream.id).second) {
                return fail("duplicate stream id");
            }
        }
        if (!stream.physicalCameraId.empty()) {
            return fail("physical camera streams are unsupported");
        }
        if (stream.rotation != StreamRotation::ROTATION_0) {
            return fail("stream rotation is unsupported");
        }
        // AIDL clients sometimes leave groupId at its default 0 for ordinary
        // single streams (the VTS provider test does this). Positive group IDs
        // indicate multi-resolution output, which is not advertised.
        if (stream.groupId > 0) {
            return fail("multi-resolution stream groups are unsupported");
        }
        if (!stream.sensorPixelModesUsed.empty()) {
            for (const SensorPixelMode mode : stream.sensorPixelModesUsed) {
                if (mode != SensorPixelMode::ANDROID_SENSOR_PIXEL_MODE_DEFAULT) {
                    return fail("maximum-resolution sensor pixel mode is unsupported");
                }
            }
        }
        const int64_t dynamicProfile = static_cast<int64_t>(stream.dynamicRangeProfile);
        if (dynamicProfile != 0 &&
            dynamicProfile !=
                    static_cast<int64_t>(
                            RequestAvailableDynamicRangeProfilesMap::
                                    ANDROID_REQUEST_AVAILABLE_DYNAMIC_RANGE_PROFILES_MAP_STANDARD)) {
            return fail("non-standard dynamic range profile is unsupported");
        }
        if (stream.useCase !=
            ScalerAvailableStreamUseCases::ANDROID_SCALER_AVAILABLE_STREAM_USE_CASES_DEFAULT) {
            return fail("stream use cases are unsupported");
        }
        if (stream.colorSpace != -1 && stream.colorSpace != 0) {
            return fail("color space profiles are unsupported");
        }

        SupportedOutputSize supported{};
        if (!findSupportedSize(profile, stream.width, stream.height, &supported)) {
            return fail("unsupported stream size");
        }

        StreamSpec spec;
        spec.id = stream.id;
        spec.width = stream.width;
        spec.height = stream.height;
        spec.requestedFormat = stream.format;
        spec.dataSpace = stream.dataSpace;
        spec.usage = static_cast<uint64_t>(stream.usage);
        spec.bufferSize = stream.bufferSize;
        spec.maxBuffers = kMaxBuffersPerStream;

        if (stream.format == PixelFormat::YCBCR_420_888) {
            spec.overrideFormat = PixelFormat::YCBCR_420_888;
            spec.isYuv = true;
        } else if (stream.format == PixelFormat::IMPLEMENTATION_DEFINED) {
            spec.overrideFormat = PixelFormat::YCBCR_420_888;
            spec.isYuv = true;
        } else if (stream.format == PixelFormat::BLOB) {
            spec.overrideFormat = PixelFormat::BLOB;
            spec.isBlob = true;
        } else {
            return fail("unsupported stream pixel format");
        }
        if (!validateUsage(spec.usage, spec.isBlob, error)) {
            return Status::ILLEGAL_ARGUMENT;
        }
        if (!validateDataSpace(spec.dataSpace, spec.isBlob, error)) {
            return Status::ILLEGAL_ARGUMENT;
        }
        if (spec.isBlob) {
            ++blobCount;
            if (forConfigure) {
                if (spec.bufferSize < static_cast<int32_t>(sizeof(::aidl::android::hardware::camera::device::CameraBlob)) ||
                    spec.bufferSize > kMaxJpegSize) {
                    return fail("invalid JPEG BLOB bufferSize");
                }
            }
        } else {
            ++yuvCount;
            if (spec.dataSpace != Dataspace::UNKNOWN) {
                StreamColorConfig streamColor;
                streamColor.valid = true;
                switch (canonicalDataSpace(spec.dataSpace)) {
                    case Dataspace::JFIF:
                        streamColor.bt709 = false;
                        streamColor.fullRange = true;
                        break;
                    case Dataspace::BT601_625:
                    case Dataspace::BT601_525:
                        streamColor.bt709 = false;
                        streamColor.fullRange = false;
                        break;
                    case Dataspace::BT709:
                        streamColor.bt709 = true;
                        streamColor.fullRange = false;
                        break;
                    case Dataspace::BT709_FULL_RANGE:
                        streamColor.bt709 = true;
                        streamColor.fullRange = true;
                        break;
                    default:
                        return fail("unsupported dataspace");
                }
                if (!explicitColor) {
                    color = streamColor;
                    explicitColor = true;
                } else if (color.bt709 != streamColor.bt709 ||
                           color.fullRange != streamColor.fullRange) {
                    return fail("conflicting explicit YUV dataspaces");
                }
            }
        }
        maxWidth = std::max(maxWidth, stream.width);
        maxHeight = std::max(maxHeight, stream.height);
        out->streams.push_back(spec);
    }

    if (yuvCount > kMaxYuvStreams || blobCount > kMaxBlobStreams) {
        return fail("requested output stream combination exceeds budget");
    }
    if (out->streams.empty()) {
        return fail("no output streams");
    }

    // Choose the smallest sensor mode that covers the largest requested output.
    const SensorMode& small = profile.modes[0];
    const SensorMode& full = profile.modes[1];
    if (static_cast<uint32_t>(maxWidth) <= small.width &&
        static_cast<uint32_t>(maxHeight) <= small.height) {
        out->modeIndex = 0;
        out->mode = &small;
    } else {
        out->modeIndex = 1;
        out->mode = &full;
    }

    if (!explicitColor) {
        // UNKNOWN YCbCr defaults to BT.601 below 720p and BT.709 from 720p.
        const bool hdOrAbove = maxWidth >= 1280 || maxHeight >= 720;
        color.bt709 = hdOrAbove;
        color.fullRange = false;
        color.valid = true;
    }
    out->color = color;
    out->hasBlob_ = blobCount > 0;
    return Status::OK;
}

const StreamSpec* StreamPlan::findStream(int32_t streamId) const {
    for (const StreamSpec& stream : streams) {
        if (stream.id == streamId) {
            return &stream;
        }
    }
    return nullptr;
}

}  // namespace pvhk4
