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

#include "RawIsp.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <thread>
#include <vector>
#include <linux/videodev2.h>

#include <libyuv/convert.h>
#include <libyuv/convert_from_argb.h>

namespace pvhk4 {
namespace {

constexpr uint32_t kMaxRawSample = 1023;
constexpr size_t kHistogramSize = 1024;

inline int ClampInt(int v, int lo, int hi) {
    return std::min(hi, std::max(lo, v));
}

inline uint8_t ToByte(float linear, const std::array<uint8_t, 1024>& lut) {
    const int idx = ClampInt(static_cast<int>(linear * 1023.0f + 0.5f), 0, 1023);
    return lut[idx];
}

}  // namespace

bool RawIsp::validateFrame(const RawFrameView& raw, std::string* error) {
    auto fail = [&](const char* message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    if (raw.data == nullptr) {
        return fail("null raw frame");
    }
    if (raw.width == 0 || raw.height == 0 || (raw.width & 1) != 0 || (raw.height & 1) != 0) {
        return fail("raw frame dimensions must be positive and even");
    }
    if (raw.fourcc != V4L2_PIX_FMT_SGRBG10) {
        return fail("raw frame is not V4L2_PIX_FMT_SGRBG10 (BA10)");
    }
    if (raw.stride < raw.width * 2) {
        return fail("raw stride is smaller than width * 2");
    }
    if (raw.bytesUsed > raw.mappedLength) {
        return fail("raw bytesUsed exceeds mapped buffer length");
    }
    if (raw.height > raw.bytesUsed / raw.stride) {
        return fail("raw bytesUsed does not cover all rows");
    }
    return true;
}

void RawIsp::updateToneLut(int32_t blackLevel, int32_t whiteLevel) {
    if (lutBlack_ == blackLevel && lutWhite_ == whiteLevel) {
        return;
    }
    lutBlack_ = blackLevel;
    lutWhite_ = whiteLevel;
    for (size_t i = 0; i < toneLut_.size(); ++i) {
        const float x = static_cast<float>(i) / 1023.0f;
        const float srgb =
                x <= 0.0031308f ? 12.92f * x : 1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f;
        toneLut_[i] = static_cast<uint8_t>(ClampInt(static_cast<int>(srgb * 255.0f + 0.5f), 0, 255));
    }
}

bool RawIsp::render(const RawFrameView& raw, const IspParams& params, I420Image* out,
                    std::string* error) {
    if (out == nullptr) {
        if (error != nullptr) {
            *error = "null output image";
        }
        return false;
    }
    if (!validateFrame(raw, error)) {
        return false;
    }

    const uint32_t w = raw.width;
    const uint32_t h = raw.height;
    const uint32_t stride = raw.stride;
    const int32_t black = std::clamp(params.blackLevel, 0, params.whiteLevel - 1);
    const int32_t white = std::clamp(params.whiteLevel, black + 1, static_cast<int32_t>(kMaxRawSample));
    const float invRange = 1.0f / static_cast<float>(white - black);
    updateToneLut(black, white);

    argb_.resize(static_cast<size_t>(w) * h * 4);
    if (argb_.empty()) {
        if (error != nullptr) {
            *error = "unable to allocate RGB scratch buffer";
        }
        return false;
    }

    const bool identityCcm =
            params.ccm[0] == 1.0f && params.ccm[1] == 0.0f && params.ccm[2] == 0.0f &&
            params.ccm[3] == 0.0f && params.ccm[4] == 1.0f && params.ccm[5] == 0.0f &&
            params.ccm[6] == 0.0f && params.ccm[7] == 0.0f && params.ccm[8] == 1.0f;

    auto rawAt = [&](int x, int y) -> int {
        x = ClampInt(x, 0, static_cast<int>(w) - 1);
        y = ClampInt(y, 0, static_cast<int>(h) - 1);
        const uint8_t* row = raw.data + static_cast<size_t>(y) * stride;
        return (row[2 * x] | (static_cast<int>(row[2 * x + 1]) << 8)) & kMaxRawSample;
    };

    // V4L2_PIX_FMT_SGRBG10 in this tree is MEDIA_BUS_FMT_SGRBG10_1X10:
    //   (even,even) = Gr, (odd,even) = R, (even,odd) = B, (odd,odd) = Gb.
    // Bilinear interpolation at every output pixel preserves 720p/1080p and
    // full-resolution detail and is intentionally free of spatial filtering.
    if (identityCcm) {
        // Fast path: fold black-level subtraction, white-balance gains and the
        // sRGB tone curve into one lookup per raw sample value (1024 entries).
        // Averaging raw codes before lookup is valid because black/white and
        // gain are linear operations. This keeps the small-mode software ISP
        // fast enough for a realtime Camera2 preview.
        for (int i = 0; i < 1024; ++i) {
            const float lin = std::clamp(static_cast<float>(i - black) * invRange, 0.0f, 1.0f);
            channelLutR_[i] = ToByte(lin * params.gainR, toneLut_);
            channelLutG_[i] = ToByte(lin * params.gainG, toneLut_);
            channelLutB_[i] = ToByte(lin * params.gainB, toneLut_);
        }
        const auto sample = [](const uint8_t* row, uint32_t x) -> int {
            return (row[2 * x] | (static_cast<int>(row[2 * x + 1]) << 8)) & kMaxRawSample;
        };
        auto renderRows = [&](uint32_t yBegin, uint32_t yEnd) {
            for (uint32_t y = yBegin; y < yEnd; ++y) {
                uint8_t* dst = argb_.data() + static_cast<size_t>(y) * w * 4;
                const int yi = static_cast<int>(y);
                const bool yOdd = (y & 1u) != 0;
                const uint8_t* row = raw.data + static_cast<size_t>(y) * stride;
                const uint8_t* rowUp =
                        raw.data + static_cast<size_t>(ClampInt(yi - 1, 0, h - 1)) * stride;
                const uint8_t* rowDown =
                        raw.data + static_cast<size_t>(ClampInt(yi + 1, 0, h - 1)) * stride;
                for (uint32_t x = 0; x < w; ++x) {
                    int r;
                    int g;
                    int b;
                    const bool xOdd = (x & 1u) != 0;
                    const uint32_t xm = x > 0 ? x - 1 : 0;
                    const uint32_t xp = (x + 1) < w ? x + 1 : w - 1;
                    if (!xOdd && !yOdd) {
                        g = sample(row, x);
                        r = (sample(row, xm) + sample(row, xp) + 1) >> 1;
                        b = (sample(rowUp, x) + sample(rowDown, x) + 1) >> 1;
                    } else if (xOdd && !yOdd) {
                        r = sample(row, x);
                        g = (sample(row, xm) + sample(row, xp) + sample(rowUp, x) +
                             sample(rowDown, x) + 2) >> 2;
                        b = (sample(rowUp, xm) + sample(rowUp, xp) + sample(rowDown, xm) +
                             sample(rowDown, xp) + 2) >> 2;
                    } else if (!xOdd && yOdd) {
                        b = sample(row, x);
                        g = (sample(row, xm) + sample(row, xp) + sample(rowUp, x) +
                             sample(rowDown, x) + 2) >> 2;
                        r = (sample(rowUp, xm) + sample(rowUp, xp) + sample(rowDown, xm) +
                             sample(rowDown, xp) + 2) >> 2;
                    } else {
                        g = sample(row, x);
                        r = (sample(rowUp, x) + sample(rowDown, x) + 1) >> 1;
                        b = (sample(row, xm) + sample(row, xp) + 1) >> 1;
                    }
                    // libyuv ARGB layout on little endian is B, G, R, A in memory.
                    dst[0] = channelLutB_[b];
                    dst[1] = channelLutG_[g];
                    dst[2] = channelLutR_[r];
                    dst[3] = 255;
                    dst += 4;
                }
            }
        };
        const uint32_t available = std::thread::hardware_concurrency();
        const uint32_t workerCount = std::min<uint32_t>(
                4, std::max<uint32_t>(1, available > 1 ? available - 1 : 1));
        if (workerCount <= 1 || h < 64) {
            renderRows(0, h);
        } else {
            std::vector<std::thread> workers;
            workers.reserve(workerCount - 1);
            // Keep row pairs aligned with the Bayer phase (even boundaries).
            const uint32_t rowsPerWorker = ((h + workerCount - 1) / workerCount + 1) & ~1u;
            const uint32_t firstEnd = std::min(h, rowsPerWorker);
            uint32_t next = firstEnd;
            for (uint32_t i = 1; i < workerCount && next < h; ++i) {
                const uint32_t begin = next;
                const uint32_t end = std::min(h, begin + rowsPerWorker);
                next = end;
                workers.emplace_back(renderRows, begin, end);
            }
            renderRows(0, firstEnd);
            for (std::thread& worker : workers) {
                worker.join();
            }
        }
    } else {
        for (uint32_t y = 0; y < h; ++y) {
            uint8_t* dst = argb_.data() + static_cast<size_t>(y) * w * 4;
            for (uint32_t x = 0; x < w; ++x) {
                int r;
                int g;
                int b;
                const bool xOdd = (x & 1u) != 0;
                const bool yOdd = (y & 1u) != 0;
                const int xi = static_cast<int>(x);
                const int yi = static_cast<int>(y);
                if (!xOdd && !yOdd) {
                    g = rawAt(xi, yi);
                    r = (rawAt(xi - 1, yi) + rawAt(xi + 1, yi) + 1) / 2;
                    b = (rawAt(xi, yi - 1) + rawAt(xi, yi + 1) + 1) / 2;
                } else if (xOdd && !yOdd) {
                    r = rawAt(xi, yi);
                    g = (rawAt(xi - 1, yi) + rawAt(xi + 1, yi) + rawAt(xi, yi - 1) +
                         rawAt(xi, yi + 1) + 2) / 4;
                    b = (rawAt(xi - 1, yi - 1) + rawAt(xi + 1, yi - 1) + rawAt(xi - 1, yi + 1) +
                         rawAt(xi + 1, yi + 1) + 2) / 4;
                } else if (!xOdd && yOdd) {
                    b = rawAt(xi, yi);
                    g = (rawAt(xi - 1, yi) + rawAt(xi + 1, yi) + rawAt(xi, yi - 1) +
                         rawAt(xi, yi + 1) + 2) / 4;
                    r = (rawAt(xi - 1, yi - 1) + rawAt(xi + 1, yi - 1) + rawAt(xi - 1, yi + 1) +
                         rawAt(xi + 1, yi + 1) + 2) / 4;
                } else {
                    g = rawAt(xi, yi);
                    r = (rawAt(xi, yi - 1) + rawAt(xi, yi + 1) + 1) / 2;
                    b = (rawAt(xi - 1, yi) + rawAt(xi + 1, yi) + 1) / 2;
                }
                float rf = std::clamp(static_cast<float>(r - black) * invRange, 0.0f, 1.0f) * params.gainR;
                float gf = std::clamp(static_cast<float>(g - black) * invRange, 0.0f, 1.0f) * params.gainG;
                float bf = std::clamp(static_cast<float>(b - black) * invRange, 0.0f, 1.0f) * params.gainB;
                const float nr = params.ccm[0] * rf + params.ccm[1] * gf + params.ccm[2] * bf;
                const float ng = params.ccm[3] * rf + params.ccm[4] * gf + params.ccm[5] * bf;
                const float nb = params.ccm[6] * rf + params.ccm[7] * gf + params.ccm[8] * bf;
                rf = std::clamp(nr, 0.0f, 1.0f);
                gf = std::clamp(ng, 0.0f, 1.0f);
                bf = std::clamp(nb, 0.0f, 1.0f);
                dst[0] = ToByte(bf, toneLut_);
                dst[1] = ToByte(gf, toneLut_);
                dst[2] = ToByte(rf, toneLut_);
                dst[3] = 255;
                dst += 4;
            }
        }
    }

    out->allocate(w, h);
    if (!out->valid()) {
        if (error != nullptr) {
            *error = "unable to allocate I420 frame";
        }
        return false;
    }

    int res = 0;
    if (!params.bt709 && !params.fullRange) {
        res = libyuv::ARGBToI420(argb_.data(), static_cast<int>(w * 4), out->y.data(),
                                 static_cast<int>(out->strideY), out->u.data(),
                                 static_cast<int>(out->strideU), out->v.data(),
                                 static_cast<int>(out->strideV), static_cast<int>(w),
                                 static_cast<int>(h));
    } else if (!params.bt709 && params.fullRange) {
        res = libyuv::ARGBToJ420(argb_.data(), static_cast<int>(w * 4), out->y.data(),
                                 static_cast<int>(out->strideY), out->u.data(),
                                 static_cast<int>(out->strideU), out->v.data(),
                                 static_cast<int>(out->strideV), static_cast<int>(w),
                                 static_cast<int>(h));
    } else if (!convertBt709(w, h, params.fullRange, out)) {
        if (error != nullptr) {
            *error = "BT.709 I420 conversion failed";
        }
        return false;
    }
    if (res != 0 && !params.bt709) {
        if (error != nullptr) {
            *error = "libyuv ARGBToI420 failed";
        }
        return false;
    }
    return true;
}

bool RawIsp::convertBt709(uint32_t width, uint32_t height, bool fullRange, I420Image* out) {
    // Integer BT.709 conversion (kr=0.2126, kg=0.7152, kb=0.0722). Keeping
    // this path integer-only avoids the per-pixel floating-point divisions of
    // the initial bring-up implementation while preserving the exact BT.709
    // matrix and full/limited range scaling.
    constexpr int kKr16 = 13933;  // 0.2126 * 65536
    constexpr int kKg16 = 46871;  // 0.7152 * 65536
    constexpr int kKb16 = 4732;   // 0.0722 * 65536
    constexpr int kCbFull16 = 35320;   // 65536 / (2 * (1 - kb))
    constexpr int kCrFull16 = 41615;   // 65536 / (2 * (1 - kr))
    const int cbScale = fullRange ? kCbFull16 : (kCbFull16 * 224 + 127) / 255;
    const int crScale = fullRange ? kCrFull16 : (kCrFull16 * 224 + 127) / 255;
    std::array<uint8_t, 256> yTable{};
    for (int i = 0; i < 256; ++i) {
        if (fullRange) {
            yTable[i] = static_cast<uint8_t>(i);
        } else {
            yTable[i] = static_cast<uint8_t>(ClampInt(16 + (i * 219 + 127) / 255, 0, 255));
        }
    }

    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* src = argb_.data() + static_cast<size_t>(y) * width * 4;
        uint8_t* yRow = out->y.data() + static_cast<size_t>(y) * out->strideY;
        for (uint32_t x = 0; x < width; ++x) {
            const int b = src[4 * x];
            const int g = src[4 * x + 1];
            const int r = src[4 * x + 2];
            const int y16 = (kKr16 * r + kKg16 * g + kKb16 * b + 32768) >> 16;
            yRow[x] = yTable[static_cast<size_t>(ClampInt(y16, 0, 255))];
        }
    }

    const uint32_t cw = (width + 1) / 2;
    const uint32_t ch = (height + 1) / 2;
    for (uint32_t cy = 0; cy < ch; ++cy) {
        const uint32_t y0 = cy * 2;
        const uint32_t y1 = std::min(y0 + 1, height - 1);
        const uint8_t* row0 = argb_.data() + static_cast<size_t>(y0) * width * 4;
        const uint8_t* row1 = argb_.data() + static_cast<size_t>(y1) * width * 4;
        uint8_t* uRow = out->u.data() + static_cast<size_t>(cy) * out->strideU;
        uint8_t* vRow = out->v.data() + static_cast<size_t>(cy) * out->strideV;
        for (uint32_t cx = 0; cx < cw; ++cx) {
            const uint32_t x0 = cx * 2;
            const uint32_t x1 = std::min(x0 + 1, width - 1);
            const int b = (row0[4 * x0] + row0[4 * x1] + row1[4 * x0] + row1[4 * x1] + 2) >> 2;
            const int g = (row0[4 * x0 + 1] + row0[4 * x1 + 1] + row1[4 * x0 + 1] +
                           row1[4 * x1 + 1] + 2) >> 2;
            const int r = (row0[4 * x0 + 2] + row0[4 * x1 + 2] + row1[4 * x0 + 2] +
                           row1[4 * x1 + 2] + 2) >> 2;
            const int y16 = (kKr16 * r + kKg16 * g + kKb16 * b + 32768) >> 16;
            const int cb = 128 + (((b - y16) * cbScale + 32768) >> 16);
            const int cr = 128 + (((r - y16) * crScale + 32768) >> 16);
            uRow[cx] = static_cast<uint8_t>(ClampInt(cb, 0, 255));
            vRow[cx] = static_cast<uint8_t>(ClampInt(cr, 0, 255));
        }
    }
    return true;
}

bool RawIsp::analyze(const RawFrameView& raw, int32_t blackLevel, int32_t whiteLevel,
                     RawStats* stats, std::string* error) const {
    if (stats == nullptr) {
        if (error != nullptr) {
            *error = "null raw stats";
        }
        return false;
    }
    if (!validateFrame(raw, error)) {
        return false;
    }
    *stats = RawStats{};

    const int32_t black = std::clamp(blackLevel, 0, whiteLevel - 1);
    const int32_t white = std::clamp(whiteLevel, black + 1, 1023);
    const uint32_t w = raw.width;
    const uint32_t h = raw.height;
    const uint32_t stride = raw.stride;
    // Center 60% of each dimension; step by whole 2x2 Bayer blocks so the GRBG
    // phase is preserved.
    const uint32_t x0 = ((w / 5) + 1) & ~1u;
    const uint32_t x1 = ((w - w / 5)) & ~1u;
    const uint32_t y0 = ((h / 5) + 1) & ~1u;
    const uint32_t y1 = ((h - h / 5)) & ~1u;
    const uint32_t step = 4;

    std::array<uint64_t, kHistogramSize> histogram{};
    uint64_t sumR = 0;
    uint64_t sumG = 0;
    uint64_t sumB = 0;
    uint64_t sumRAll = 0;
    uint64_t sumGAll = 0;
    uint64_t sumBAll = 0;
    uint64_t allSamples = 0;
    const int saturationLimit = white - 8;

    for (uint32_t y = y0; y + 1 < y1; y += step) {
        const uint8_t* row0 = raw.data + static_cast<size_t>(y) * stride;
        const uint8_t* row1 = row0 + stride;
        for (uint32_t x = x0; x + 1 < x1; x += step) {
            const int gr = (row0[2 * x] | (static_cast<int>(row0[2 * x + 1]) << 8)) & 1023;
            const int r = (row0[2 * (x + 1)] | (static_cast<int>(row0[2 * (x + 1) + 1]) << 8)) & 1023;
            const int b = (row1[2 * x] | (static_cast<int>(row1[2 * x + 1]) << 8)) & 1023;
            const int gb = (row1[2 * (x + 1)] | (static_cast<int>(row1[2 * (x + 1) + 1]) << 8)) & 1023;
            const int g = (gr + gb + 1) / 2;
            const int clampedR = std::min(white, std::max(black, r));
            const int clampedG = std::min(white, std::max(black, g));
            const int clampedB = std::min(white, std::max(black, b));
            sumRAll += static_cast<uint64_t>(clampedR - black);
            sumGAll += static_cast<uint64_t>(clampedG - black);
            sumBAll += static_cast<uint64_t>(clampedB - black);
            histogram[static_cast<size_t>(std::clamp(g, 0, 1023))]++;
            ++allSamples;
            if (r >= saturationLimit || gr >= saturationLimit || b >= saturationLimit ||
                gb >= saturationLimit) {
                ++stats->saturatedSamples;
                continue;
            }
            sumR += static_cast<uint64_t>(std::max(0, r - black));
            sumG += static_cast<uint64_t>(std::max(0, g - black));
            sumB += static_cast<uint64_t>(std::max(0, b - black));
            ++stats->validSamples;
        }
    }

    const double invAll = allSamples > 0 ? 1.0 / static_cast<double>(allSamples) : 0.0;
    stats->meanRAll = sumRAll * invAll + black;
    stats->meanGAll = sumGAll * invAll + black;
    stats->meanBAll = sumBAll * invAll + black;

    if (stats->validSamples == 0) {
        stats->saturatedSamples = std::max<uint64_t>(1, stats->saturatedSamples);
        stats->meanR = stats->meanG = stats->meanB = white;
        stats->p50G = stats->p90G = white;
        return true;
    }

    const double inv = 1.0 / static_cast<double>(stats->validSamples);
    stats->meanR = sumR * inv + black;
    stats->meanG = sumG * inv + black;
    stats->meanB = sumB * inv + black;

    const uint64_t target50 = allSamples / 2;
    const uint64_t target90 = allSamples * 9 / 10;
    uint64_t cumulative = 0;
    bool found50 = false;
    bool found90 = false;
    for (uint32_t i = 0; i < histogram.size(); ++i) {
        cumulative += histogram[i];
        if (!found50 && cumulative >= target50) {
            stats->p50G = static_cast<int32_t>(i);
            found50 = true;
        }
        if (!found90 && cumulative >= target90) {
            stats->p90G = static_cast<int32_t>(i);
            found90 = true;
            break;
        }
    }
    return true;
}

}  // namespace pvhk4
