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

#include <cutils/native_handle.h>
#include <HandleImporter.h>

#include "CommonTypes.h"

namespace pvhk4 {

class YuvWriter {
  public:
    // Center-crops the I420 image for the output aspect ratio and scales it to
    // outWidth x outHeight. cropRect uses the active-array coordinate system
    // and is passed as [left, top, right, bottom) with right/bottom exclusive.
    static bool cropScaleI420(const I420Image& src, uint32_t activeWidth, uint32_t activeHeight,
                              int32_t left, int32_t top, int32_t right, int32_t bottom,
                              uint32_t outWidth, uint32_t outHeight, I420Image* dst,
                              std::string* error);

    bool writeYuv420(buffer_handle_t handle, uint64_t usage, const I420Image& src,
                     uint32_t activeWidth, uint32_t activeHeight, int32_t left, int32_t top,
                     int32_t right, int32_t bottom, uint32_t outWidth, uint32_t outHeight,
                     int32_t* releaseFence, std::string* error);

  private:
    ::android::hardware::camera::common::helper::HandleImporter importer_;
    I420Image scratch_;
};

}  // namespace pvhk4
