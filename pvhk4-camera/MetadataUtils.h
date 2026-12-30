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

#include <aidl/android/hardware/camera/device/CameraMetadata.h>
#include <aidl/android/hardware/camera/common/Status.h>
#include <CameraMetadata.h>

namespace pvhk4 {

using Meta = ::android::hardware::camera::common::helper::CameraMetadata;
using WireMeta = ::aidl::android::hardware::camera::device::CameraMetadata;

// Serializes a libcamera_metadata buffer into the AIDL byte vector.
bool SerializeMetadata(const Meta& src, WireMeta* out);

// Parses and clones an untrusted AIDL metadata blob. Empty input is reported
// via *isEmpty with an empty output and true return. Malformed input returns
// false and leaves out untouched.
bool ParseMetadata(const WireMeta& src, Meta* out, bool* isEmpty, std::string* error);

// Same as ParseMetadata but treats an empty blob as an error when
// allowEmpty is false.
bool ParseMetadata(const WireMeta& src, Meta* out, bool allowEmpty, std::string* error);

}  // namespace pvhk4
