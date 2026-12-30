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

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include <cutils/native_handle.h>
#include <HandleImporter.h>

#include "CommonTypes.h"
#include "MetadataUtils.h"
#include "SensorProfiles.h"
#include "StreamPlan.h"
#include "YuvWriter.h"

namespace pvhk4 {

class JpegWriter {
  public:
    // Scales/crops, encodes the JPEG and its thumbnail/EXIF into an internal
    // buffer. Call before waiting for the gralloc acquire fence.
    bool prepare(const I420Image& src, const SensorProfile& profile, uint32_t activeWidth,
                 uint32_t activeHeight, int32_t cropLeft, int32_t cropTop, int32_t cropRight,
                 int32_t cropBottom, uint32_t width, uint32_t height, const ControlInputs& request,
                 const CameraControls& controls, const Meta& characteristics, const Meta& settings,
                 const StreamColorConfig& color, size_t capacity, std::string* error);

    // Copies the prepared JPEG into the locked BLOB buffer and appends the
    // CameraBlob transport footer at base + capacity - sizeof(CameraBlob).
    bool writeToBuffer(buffer_handle_t handle, uint64_t usage, size_t capacity,
                       int32_t* releaseFence, std::string* error);

    size_t encodedSize() const { return jpegSize_; }
    const uint8_t* encodedData() const { return encoded_.data(); }

  private:
    bool convertToArgb(const I420Image& image, const StreamColorConfig& color,
                       std::vector<uint8_t>* argb, std::string* error);

    ::android::hardware::camera::common::helper::HandleImporter importer_;
    I420Image main_;
    I420Image thumb_;
    std::vector<uint8_t> argb_;
    std::vector<uint8_t> thumbArgb_;
    std::vector<uint8_t> encoded_;
    std::vector<uint8_t> thumbEncoded_;
    size_t jpegSize_ = 0;
    size_t capacity_ = 0;
};

}  // namespace pvhk4
