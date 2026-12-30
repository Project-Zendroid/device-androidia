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
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "CommonTypes.h"

namespace pvhk4 {

// Direct V4L2 BA10 (SGRBG10_1X10) -> RGB -> I420 software ISP used for the
// initial bring-up. It deliberately keeps the interpolation simple and
// deterministic so field/stride/color bugs are easy to isolate.
class RawIsp {
  public:
    static bool validateFrame(const RawFrameView& raw, std::string* error);

    // Full-resolution bilinear demosaic. The output image is always the full
    // active mode size; per-stream cropping and scaling happens in YuvWriter.
    bool render(const RawFrameView& raw, const IspParams& params, I420Image* out,
                std::string* error);

    // Computes a robust center crop green histogram and unsaturated Bayer
    // channel means used by AutoControl. This does not modify the frame.
    bool analyze(const RawFrameView& raw, int32_t blackLevel, int32_t whiteLevel,
                 RawStats* stats, std::string* error) const;

  private:
    void updateToneLut(int32_t blackLevel, int32_t whiteLevel);
    bool convertBt709(const uint32_t width, const uint32_t height, bool fullRange, I420Image* out);

    std::vector<uint8_t> argb_;
    std::array<uint8_t, 1024> toneLut_{};
    std::array<uint8_t, 1024> channelLutR_{};
    std::array<uint8_t, 1024> channelLutG_{};
    std::array<uint8_t, 1024> channelLutB_{};
    int32_t lutBlack_ = -1;
    int32_t lutWhite_ = -1;
};

}  // namespace pvhk4
