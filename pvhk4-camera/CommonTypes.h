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
#include <cstdint>
#include <string>
#include <vector>

namespace pvhk4 {

// A contiguous, self-owned I420 image. All planes are tightly packed except
// that each row has its own stride so libyuv can operate directly on the image.
struct I420Image {
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t strideY = 0;
    uint32_t strideU = 0;
    uint32_t strideV = 0;
    std::vector<uint8_t> y;
    std::vector<uint8_t> u;
    std::vector<uint8_t> v;

    void allocate(uint32_t w, uint32_t h) {
        if (width == w && height == h && !y.empty() && !u.empty() && !v.empty()) {
            return;
        }
        width = w;
        height = h;
        strideY = w;
        strideU = (w + 1) / 2;
        strideV = (w + 1) / 2;
        y.resize(static_cast<size_t>(strideY) * h);
        const uint32_t ch = (h + 1) / 2;
        u.resize(static_cast<size_t>(strideU) * ch);
        v.resize(static_cast<size_t>(strideV) * ch);
    }

    bool valid() const {
        return width != 0 && height != 0 && y.size() >= static_cast<size_t>(strideY) * height &&
               u.size() >= static_cast<size_t>(strideU) * ((height + 1) / 2) &&
               v.size() >= static_cast<size_t>(strideV) * ((height + 1) / 2);
    }
};

struct RawFrameView {
    const uint8_t* data = nullptr;
    size_t mappedLength = 0;
    size_t bytesUsed = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t stride = 0;
    uint32_t fourcc = 0;
    uint32_t sequence = 0;
    uint32_t v4l2Flags = 0;
    int64_t timestampNs = 0;
};

struct IspParams {
    int32_t blackLevel = 64;
    int32_t whiteLevel = 1023;
    float gainR = 1.0f;
    float gainG = 1.0f;
    float gainB = 1.0f;
    std::array<float, 9> ccm{1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f};
    // False: BT.601. True: BT.709. Full range is used for JPEG-compatible I420.
    bool bt709 = false;
    bool fullRange = false;
};

struct RawStats {
    uint64_t validSamples = 0;
    uint64_t saturatedSamples = 0;
    // Unsaturated means for AWB.
    double meanR = 0.0;
    double meanG = 0.0;
    double meanB = 0.0;
    // All-sample means (including clipped pixels) for AE. Keeping clipped
    // pixels in the AE statistic prevents high exposure from looking darker
    // because bright blocks were discarded.
    double meanRAll = 0.0;
    double meanGAll = 0.0;
    double meanBAll = 0.0;
    int32_t p50G = 0;
    int32_t p90G = 0;
};

struct ControlInputs {
    uint8_t controlMode = 1;  // ANDROID_CONTROL_MODE_AUTO
    uint8_t aeMode = 1;       // ANDROID_CONTROL_AE_MODE_ON
    uint8_t awbMode = 1;      // ANDROID_CONTROL_AWB_MODE_AUTO
    uint8_t afMode = 0;       // ANDROID_CONTROL_AF_MODE_OFF
    uint8_t aeLock = 0;
    uint8_t awbLock = 0;
    uint8_t aePrecaptureTrigger = 0;
    uint8_t afTrigger = 0;
    int32_t aeTargetFpsMin = 15;
    int32_t aeTargetFpsMax = 30;
    float zoomRatio = 1.0f;
    int32_t aeExposureCompensation = 0;
    int64_t requestedExposureTimeNs = 0;
    int32_t requestedSensitivity = 0;
    int64_t requestedFrameDurationNs = 0;
    bool hasExposureTime = false;
    bool hasSensitivity = false;
    bool hasFrameDuration = false;
    std::array<float, 4> requestedColorGains{1.f, 1.f, 1.f, 1.f};
    bool hasColorGains = false;
    int32_t jpegOrientation = 0;
    uint8_t jpegQuality = 90;
    uint8_t jpegThumbnailQuality = 85;
    int32_t jpegThumbnailWidth = 0;
    int32_t jpegThumbnailHeight = 0;
    int32_t cropLeft = 0;
    int32_t cropTop = 0;
    int32_t cropRight = 0;
    int32_t cropBottom = 0;
    uint8_t captureIntent = 1;
    bool hasRequestId = false;
    int32_t requestId = 0;
};

struct CameraControls {
    int32_t exposureLines = 0;
    int32_t analogGain = 0;
    int32_t digitalGain = 0;
    int32_t vblank = 0;
    int64_t exposureTimeNs = 0;
    int32_t sensitivityIso = 0;
    int64_t frameDurationNs = 0;
    float gainR = 1.0f;
    float gainG = 1.0f;
    float gainB = 1.0f;
    std::array<float, 4> colorGains{1.f, 1.f, 1.f, 1.f};
    uint8_t controlMode = 1;
    uint8_t aeMode = 1;
    uint8_t awbMode = 1;
    uint8_t afMode = 0;
    uint8_t aeLock = 0;
    uint8_t awbLock = 0;
    uint8_t aePrecaptureTrigger = 0;
    uint8_t afTrigger = 0;
    std::array<int32_t, 2> aeTargetFpsRange{15, 30};
    float zoomRatio = 1.0f;
    uint8_t aeState = 0;
    uint8_t awbState = 0;
    uint8_t afState = 0;
    uint8_t lensState = 0;
    uint8_t flashState = 0;
    int32_t aeExposureCompensation = 0;
    int32_t requestId = 0;
    bool hasRequestId = false;
    uint8_t captureIntent = 1;
    int64_t rollingShutterSkewNs = 0;
};

struct Frame {
    I420Image image;
    uint32_t rawWidth = 0;
    uint32_t rawHeight = 0;
    uint32_t sequence = 0;
    int64_t timestampNs = 0;
    CameraControls controls;
};

}  // namespace pvhk4
