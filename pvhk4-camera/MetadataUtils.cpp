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

#include "MetadataUtils.h"

#include <algorithm>
#include <cstring>
#include <system/camera_metadata.h>

namespace pvhk4 {
namespace {

constexpr size_t kMaxMetadataBytes = 512 * 1024;

}  // namespace

bool SerializeMetadata(const Meta& src, WireMeta* out) {
    if (out == nullptr) {
        return false;
    }
    out->metadata.clear();
    if (src.entryCount() == 0) {
        return true;
    }
    const camera_metadata_t* raw = src.getAndLock();
    if (raw == nullptr) {
        return false;
    }
    const size_t size = get_camera_metadata_size(raw);
    if (size > kMaxMetadataBytes) {
        src.unlock(raw);
        return false;
    }
    const auto* begin = reinterpret_cast<const uint8_t*>(raw);
    out->metadata.assign(begin, begin + size);
    return src.unlock(raw) == 0;
}

bool ParseMetadata(const WireMeta& src, Meta* out, bool* isEmpty, std::string* error) {
    if (out == nullptr || isEmpty == nullptr) {
        if (error != nullptr) {
            *error = "null metadata output";
        }
        return false;
    }
    *isEmpty = src.metadata.empty();
    if (src.metadata.empty()) {
        out->clear();
        return true;
    }
    if (src.metadata.size() > kMaxMetadataBytes || (src.metadata.size() % 4) != 0) {
        if (error != nullptr) {
            *error = "camera metadata size/alignment is invalid";
        }
        return false;
    }

    // Copy into an explicitly aligned buffer so a misaligned wire vector can
    // never make libcamera_metadata read through an unaligned pointer.
    std::vector<uint32_t> aligned((src.metadata.size() + 3) / 4);
    memcpy(aligned.data(), src.metadata.data(), src.metadata.size());
    const auto* raw = reinterpret_cast<const camera_metadata_t*>(aligned.data());
    size_t expectedSize = src.metadata.size();
    if (validate_camera_metadata_structure(raw, &expectedSize) != 0 ||
        get_camera_metadata_size(raw) != expectedSize) {
        if (error != nullptr) {
            *error = "camera metadata structure validation failed";
        }
        return false;
    }
    camera_metadata_t* cloned = clone_camera_metadata(raw);
    if (cloned == nullptr) {
        if (error != nullptr) {
            *error = "failed to clone camera metadata";
        }
        return false;
    }
    out->acquire(cloned);
    return true;
}

bool ParseMetadata(const WireMeta& src, Meta* out, bool allowEmpty, std::string* error) {
    bool isEmpty = false;
    if (!ParseMetadata(src, out, &isEmpty, error)) {
        return false;
    }
    if (isEmpty && !allowEmpty) {
        if (error != nullptr) {
            *error = "camera metadata is empty";
        }
        return false;
    }
    return true;
}

}  // namespace pvhk4
