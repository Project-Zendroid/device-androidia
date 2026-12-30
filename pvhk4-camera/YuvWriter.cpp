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

#include "YuvWriter.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <ui/Rect.h>

#include <libyuv/convert.h>
#include <libyuv/scale.h>

namespace pvhk4 {
namespace {

int ClampInt(int v, int lo, int hi) {
    return std::min(hi, std::max(lo, v));
}

int EvenFloor(int v) {
    return v & ~1;
}

}  // namespace

bool YuvWriter::cropScaleI420(const I420Image& src, uint32_t activeWidth, uint32_t activeHeight,
                              int32_t left, int32_t top, int32_t right, int32_t bottom,
                              uint32_t outWidth, uint32_t outHeight, I420Image* dst,
                              std::string* error) {
    auto fail = [&](const char* message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    if (dst == nullptr) {
        return fail("null scale destination");
    }
    if (!src.valid() || activeWidth == 0 || activeHeight == 0 || outWidth == 0 || outHeight == 0 ||
        (outWidth & 1u) != 0 || (outHeight & 1u) != 0) {
        return fail("invalid crop/scale dimensions");
    }
    if (right <= left || bottom <= top) {
        return fail("empty crop rectangle");
    }
    left = ClampInt(left, 0, static_cast<int>(activeWidth) - 1);
    top = ClampInt(top, 0, static_cast<int>(activeHeight) - 1);
    right = ClampInt(right, left + 1, static_cast<int>(activeWidth));
    bottom = ClampInt(bottom, top + 1, static_cast<int>(activeHeight));

    const double scaleX = static_cast<double>(src.width) / activeWidth;
    const double scaleY = static_cast<double>(src.height) / activeHeight;
    int x0 = EvenFloor(ClampInt(static_cast<int>(std::lround(left * scaleX)), 0,
                                static_cast<int>(src.width) - 2));
    int y0 = EvenFloor(ClampInt(static_cast<int>(std::lround(top * scaleY)), 0,
                                static_cast<int>(src.height) - 2));
    int x1 = EvenFloor(ClampInt(static_cast<int>(std::lround(right * scaleX)), x0 + 2,
                                static_cast<int>(src.width)));
    int y1 = EvenFloor(ClampInt(static_cast<int>(std::lround(bottom * scaleY)), y0 + 2,
                                static_cast<int>(src.height)));
    if (x1 <= x0) {
        x1 = std::min(static_cast<int>(src.width), x0 + 2);
    }
    if (y1 <= y0) {
        y1 = std::min(static_cast<int>(src.height), y0 + 2);
    }
    if (x1 - x0 < 2 || y1 - y0 < 2) {
        return fail("crop resolves to fewer than 2x2 source pixels");
    }

    // Camera2 crop rules: additional per-stream cropping is centered inside the
    // requested crop region to preserve the output stream's aspect ratio.
    int cropW = x1 - x0;
    int cropH = y1 - y0;
    const double targetAspect = static_cast<double>(outWidth) / outHeight;
    const double cropAspect = static_cast<double>(cropW) / cropH;
    if (cropAspect > targetAspect) {
        int newW = EvenFloor(static_cast<int>(std::lround(cropH * targetAspect)));
        newW = ClampInt(newW, 2, cropW);
        x0 = EvenFloor(x0 + (cropW - newW) / 2);
        x0 = ClampInt(x0, 0, static_cast<int>(src.width) - newW);
        x1 = x0 + newW;
        cropW = newW;
    } else if (cropAspect < targetAspect) {
        int newH = EvenFloor(static_cast<int>(std::lround(cropW / targetAspect)));
        newH = ClampInt(newH, 2, cropH);
        y0 = EvenFloor(y0 + (cropH - newH) / 2);
        y0 = ClampInt(y0, 0, static_cast<int>(src.height) - newH);
        y1 = y0 + newH;
        cropH = newH;
    }
    x0 = EvenFloor(std::clamp(x0, 0, static_cast<int>(src.width) - 2));
    y0 = EvenFloor(std::clamp(y0, 0, static_cast<int>(src.height) - 2));
    x1 = EvenFloor(std::clamp(x1, x0 + 2, static_cast<int>(src.width)));
    y1 = EvenFloor(std::clamp(y1, y0 + 2, static_cast<int>(src.height)));

    dst->allocate(outWidth, outHeight);
    if (!dst->valid()) {
        return fail("unable to allocate scaled I420 output");
    }

    const uint8_t* srcY = src.y.data() + static_cast<size_t>(y0) * src.strideY + x0;
    const uint8_t* srcU = src.u.data() + static_cast<size_t>(y0 / 2) * src.strideU + x0 / 2;
    const uint8_t* srcV = src.v.data() + static_cast<size_t>(y0 / 2) * src.strideV + x0 / 2;
    const int finalW = x1 - x0;
    const int finalH = y1 - y0;
    int res = 0;
    if (static_cast<uint32_t>(finalW) == outWidth && static_cast<uint32_t>(finalH) == outHeight) {
        res = libyuv::I420Copy(srcY, static_cast<int>(src.strideY), srcU,
                               static_cast<int>(src.strideU), srcV,
                               static_cast<int>(src.strideV), dst->y.data(),
                               static_cast<int>(dst->strideY), dst->u.data(),
                               static_cast<int>(dst->strideU), dst->v.data(),
                               static_cast<int>(dst->strideV), static_cast<int>(outWidth),
                               static_cast<int>(outHeight));
    } else {
        const double ratio =
                std::max(static_cast<double>(outWidth) / finalW,
                         static_cast<double>(outHeight) / finalH);
        const libyuv::FilterMode filter =
                ratio < 0.5 ? libyuv::kFilterBox : libyuv::kFilterBilinear;
        res = libyuv::I420Scale(srcY, static_cast<int>(src.strideY), srcU,
                                static_cast<int>(src.strideU), srcV,
                                static_cast<int>(src.strideV), finalW, finalH, dst->y.data(),
                                static_cast<int>(dst->strideY), dst->u.data(),
                                static_cast<int>(dst->strideU), dst->v.data(),
                                static_cast<int>(dst->strideV), static_cast<int>(outWidth),
                                static_cast<int>(outHeight), filter);
    }
    if (res != 0) {
        return fail("libyuv I420 scale/copy failed");
    }
    return true;
}

bool YuvWriter::writeYuv420(buffer_handle_t handle, uint64_t usage, const I420Image& src,
                            uint32_t activeWidth, uint32_t activeHeight, int32_t left, int32_t top,
                            int32_t right, int32_t bottom, uint32_t outWidth, uint32_t outHeight,
                            int32_t* releaseFence, std::string* error) {
    if (releaseFence != nullptr) {
        *releaseFence = -1;
    }
    if (handle == nullptr) {
        if (error != nullptr) {
            *error = "null gralloc output handle";
        }
        return false;
    }
    if (!cropScaleI420(src, activeWidth, activeHeight, left, top, right, bottom, outWidth,
                       outHeight, &scratch_, error)) {
        return false;
    }

    android::Rect region{0, 0, static_cast<int32_t>(outWidth), static_cast<int32_t>(outHeight)};
    android_ycbcr layout = importer_.lockYCbCr(handle, usage, region);
    if (layout.y == nullptr || layout.cb == nullptr || layout.cr == nullptr) {
        if (error != nullptr) {
            *error = "lockYCbCr failed for output buffer";
        }
        return false;
    }
    if (layout.ystride < outWidth || layout.chroma_step == 0 ||
        ((outWidth / 2 - 1) * layout.chroma_step + 1) > layout.cstride) {
        importer_.unlock(handle);
        if (error != nullptr) {
            *error = "unexpected gralloc YCbCr layout";
        }
        return false;
    }

    for (uint32_t y = 0; y < outHeight; ++y) {
        memcpy(static_cast<uint8_t*>(layout.y) + static_cast<size_t>(y) * layout.ystride,
               scratch_.y.data() + static_cast<size_t>(y) * scratch_.strideY, outWidth);
    }
    const uint32_t cw = outWidth / 2;
    const uint32_t ch = outHeight / 2;
    for (uint32_t y = 0; y < ch; ++y) {
        auto* cbRow = static_cast<uint8_t*>(layout.cb) + static_cast<size_t>(y) * layout.cstride;
        auto* crRow = static_cast<uint8_t*>(layout.cr) + static_cast<size_t>(y) * layout.cstride;
        const uint8_t* srcU = scratch_.u.data() + static_cast<size_t>(y) * scratch_.strideU;
        const uint8_t* srcV = scratch_.v.data() + static_cast<size_t>(y) * scratch_.strideV;
        for (uint32_t x = 0; x < cw; ++x) {
            cbRow[static_cast<size_t>(x) * layout.chroma_step] = srcU[x];
            crRow[static_cast<size_t>(x) * layout.chroma_step] = srcV[x];
        }
    }

    const int fence = importer_.unlock(handle);
    if (releaseFence != nullptr) {
        *releaseFence = fence;
    }
    return true;
}

}  // namespace pvhk4
