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
#include <aidl/android/hardware/camera/device/CameraMetadata.h>
#include <aidl/android/hardware/camera/device/RequestTemplate.h>
#include <aidl/android/hardware/camera/device/StreamConfiguration.h>

#include "CommonTypes.h"
#include "MetadataUtils.h"
#include "SensorProfiles.h"

namespace pvhk4 {

using ::aidl::android::hardware::camera::common::Status;
using ::aidl::android::hardware::camera::device::RequestTemplate;
using ::aidl::android::hardware::camera::device::StreamConfiguration;

class Characteristics {
  public:
    explicit Characteristics(const SensorProfile& profile);

    bool valid() const { return valid_; }
    const SensorProfile& profile() const { return profile_; }
    const Meta& metadata() const { return metadata_; }

    bool serializeStatic(WireMeta* out) const;
    bool buildDefaultRequest(RequestTemplate type, Meta* out, std::string* error) const;

    // Parses request metadata into the small control set used by the pipeline.
    // Rejects malformed or unsupported values, returns ILLEGAL_ARGUMENT-friendly
    // error text.
    bool parseRequestSettings(const Meta& settings, ControlInputs* out, std::string* error) const;

    // Builds the per-frame result metadata. cropRect is [left, top, right, bottom).
    bool makeResultMetadata(const CameraControls& controls, const int32_t cropRect[4],
                            int64_t timestampNs, WireMeta* out) const;

    // Validates a V3 session configuration and returns only the two tags defined
    // for session characteristics.
    Status getSessionCharacteristics(const StreamConfiguration& config, WireMeta* out,
                                     std::string* error) const;

  private:
    static Meta MakeTemplate(const SensorProfile& profile, RequestTemplate type);
    static Meta MakeResultMeta(const SensorProfile& profile, const CameraControls& controls,
                               const int32_t cropRect[4], int64_t timestampNs);
    static std::vector<int32_t> CollectKeys(const Meta& metadata);
    static Meta BuildStaticMetadata(const SensorProfile& profile);
    static void ComputeExposureRange(const SensorProfile& profile, int64_t* minNs, int64_t* maxNs);

    SensorProfile profile_;
    Meta metadata_;
    bool valid_ = false;
};

}  // namespace pvhk4
