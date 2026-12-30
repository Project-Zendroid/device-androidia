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
#include <vector>

#include <aidl/android/hardware/camera/common/Status.h>
#include <aidl/android/hardware/camera/device/StreamConfiguration.h>
#include <aidl/android/hardware/graphics/common/BufferUsage.h>
#include <aidl/android/hardware/graphics/common/Dataspace.h>
#include <aidl/android/hardware/graphics/common/PixelFormat.h>

#include "SensorProfiles.h"

namespace pvhk4 {

using ::aidl::android::hardware::camera::common::Status;
using ::aidl::android::hardware::camera::device::StreamConfiguration;
using ::aidl::android::hardware::graphics::common::BufferUsage;
using ::aidl::android::hardware::graphics::common::Dataspace;
using ::aidl::android::hardware::graphics::common::PixelFormat;

struct SupportedOutputSize {
    int32_t width = 0;
    int32_t height = 0;
    int64_t minFrameDurationNs = 0;
    int64_t stallDurationNs = 0;  // Used for BLOB stall duration.
};

struct StreamSpec {
    int32_t id = -1;
    int32_t width = 0;
    int32_t height = 0;
    PixelFormat requestedFormat = PixelFormat::UNSPECIFIED;
    PixelFormat overrideFormat = PixelFormat::UNSPECIFIED;
    Dataspace dataSpace = Dataspace::UNKNOWN;
    uint64_t usage = 0;
    int32_t bufferSize = 0;
    int32_t maxBuffers = 3;
    bool isBlob = false;
    bool isYuv = false;
};

struct StreamColorConfig {
    bool bt709 = false;
    bool fullRange = false;
    bool valid = false;
};

class StreamPlan {
  public:
    static const std::vector<SupportedOutputSize>& supportedSizes(const SensorProfile& profile);
    static bool findSupportedSize(const SensorProfile& profile, int32_t width, int32_t height,
                                  SupportedOutputSize* out);

    // Pure validation/calculation shared by isStreamCombinationSupported,
    // isStreamCombinationWithSettingsSupported, getSessionCharacteristics and
    // configureStreams. It never opens a sensor or allocates an output buffer.
    static Status build(const SensorProfile& profile, const StreamConfiguration& config,
                        bool forConfigure, bool withSessionSettings, StreamPlan* out,
                        std::string* error);

    const SensorProfile* profile = nullptr;
    const SensorMode* mode = nullptr;
    uint32_t modeIndex = 0;
    std::vector<StreamSpec> streams;
    StreamColorConfig color;
    int maxJpegSize = 16 * 1024 * 1024;

    bool hasBlob() const { return hasBlob_; }
    const StreamSpec* findStream(int32_t streamId) const;

  private:
    static Status validateSessionParams(const StreamConfiguration& config, std::string* error);
    static bool validateUsage(uint64_t usage, bool isBlob, std::string* error);
    static bool validateDataSpace(Dataspace dataSpace, bool isBlob, std::string* error);

    bool hasBlob_ = false;
};

}  // namespace pvhk4
