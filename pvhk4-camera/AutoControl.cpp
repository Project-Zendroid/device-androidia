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

#include "AutoControl.h"

#include <cmath>

#include <system/camera_metadata.h>

namespace pvhk4 {
namespace {

constexpr float kAeTargetLinear = 0.16f;
constexpr float kAeDeadband = 0.05f;
constexpr float kAeMinStep = 0.80f;
constexpr float kAeMaxStep = 1.25f;
constexpr int kAeConvergedFrames = 5;
constexpr int kAwbConvergedFrames = 5;
constexpr float kAwbSmoothing = 0.15f;
constexpr float kAwbMinGain = 0.25f;
constexpr float kAwbMaxGain = 4.0f;

}  // namespace

void AutoControl::configure(int32_t blackLevel, int32_t whiteLevel) {
    blackLevel_ = std::clamp(blackLevel, 0, whiteLevel - 1);
    whiteLevel_ = std::clamp(whiteLevel, blackLevel_ + 1, 1023);
    reset();
}

void AutoControl::reset() {
    aeMeasuredEma_ = 0.0f;
    aeEmaValid_ = false;
    awbGainR_ = 1.0f;
    awbGainG_ = 1.0f;
    awbGainB_ = 1.0f;
    aeConvergedFrames_ = 0;
    awbConvergedFrames_ = 0;
    precaptureFrames_ = 0;
    aeState_ = ANDROID_CONTROL_AE_STATE_INACTIVE;
    awbState_ = ANDROID_CONTROL_AWB_STATE_INACTIVE;
}

bool AutoControl::requestIsManual(const ControlInputs& inputs) {
    return inputs.controlMode == ANDROID_CONTROL_MODE_OFF ||
           inputs.aeMode == ANDROID_CONTROL_AE_MODE_OFF;
}

int32_t AutoControl::AlignValue(double value, const V4l2ControlRange& range) {
    if (!range.valid) {
        return static_cast<int32_t>(value);
    }
    long rounded = std::lround(value);
    if (range.step > 1) {
        const long offset = rounded - range.min;
        const long low = range.min + (offset / range.step) * range.step;
        const long high = std::min<long>(range.max, low + range.step);
        rounded = (rounded - low) <= (high - rounded) ? low : high;
    }
    return static_cast<int32_t>(std::clamp<long>(rounded, range.min, range.max));
}

AutoControl::Decision AutoControl::process(const ControlInputs& inputs, const RawStats& stats,
                                           const SensorControls& sensor,
                                           const CameraControls& frameControls) {
    Decision out;
    out.nextExposureLines = sensor.exposureLines();
    out.nextAnalogGain = sensor.analogGain();
    out.nextDigitalGain = sensor.digitalGain();
    out.renderGainR = awbGainR_;
    out.renderGainG = awbGainG_;
    out.renderGainB = awbGainB_;

    // RawStats keeps the mean in sensor code units; subtract the configured
    // black level before linearizing and normalize by the calibrated range.
    const float invRange = 1.0f / static_cast<float>(whiteLevel_ - blackLevel_);
    auto linear = [&](double rawCode) {
        return static_cast<float>(std::clamp((rawCode - blackLevel_) * invRange, 0.0, 1.0));
    };
    const bool hasValid = stats.validSamples > 0;
    const bool hasAny = stats.meanGAll > 0.0 || stats.saturatedSamples > 0;
    const float meanR = hasValid ? linear(stats.meanR) : 1.0f;
    const float meanG = hasValid ? linear(stats.meanG) : 1.0f;
    const float meanB = hasValid ? linear(stats.meanB) : 1.0f;
    const float meanGAll = hasAny ? linear(stats.meanGAll) : 1.0f;

    const bool controlAuto = inputs.controlMode != ANDROID_CONTROL_MODE_OFF;
    const bool aeAuto = controlAuto && inputs.aeMode == ANDROID_CONTROL_AE_MODE_ON;
    const bool awbAuto = controlAuto && inputs.awbMode == ANDROID_CONTROL_AWB_MODE_AUTO;

    // ---------------------------------------------------------------------
    // AWB: estimate gray-world R/B gains from unsaturated center blocks.
    // ---------------------------------------------------------------------
    if (awbAuto && !inputs.awbLock && hasValid && meanR > 0.01f && meanG > 0.01f &&
        meanB > 0.01f) {
        const float targetR = std::clamp(meanG / meanR, kAwbMinGain, kAwbMaxGain);
        const float targetB = std::clamp(meanG / meanB, kAwbMinGain, kAwbMaxGain);
        awbGainR_ = std::clamp(awbGainR_ + kAwbSmoothing * (targetR - awbGainR_), kAwbMinGain,
                               kAwbMaxGain);
        awbGainG_ = 1.0f;
        awbGainB_ = std::clamp(awbGainB_ + kAwbSmoothing * (targetB - awbGainB_), kAwbMinGain,
                               kAwbMaxGain);
        if (std::fabs(targetR - awbGainR_) < 0.015f && std::fabs(targetB - awbGainB_) < 0.015f) {
            ++awbConvergedFrames_;
        } else {
            awbConvergedFrames_ = 0;
        }
        awbState_ = awbConvergedFrames_ >= kAwbConvergedFrames
                            ? ANDROID_CONTROL_AWB_STATE_CONVERGED
                            : ANDROID_CONTROL_AWB_STATE_SEARCHING;
    } else if (awbAuto && inputs.awbLock) {
        awbConvergedFrames_ = 0;
        awbState_ = ANDROID_CONTROL_AWB_STATE_LOCKED;
    } else if (!awbAuto) {
        float requestedR = inputs.hasColorGains ? inputs.requestedColorGains[0] : 1.0f;
        float requestedG0 = inputs.hasColorGains ? inputs.requestedColorGains[1] : 1.0f;
        float requestedG1 = inputs.hasColorGains ? inputs.requestedColorGains[2] : 1.0f;
        float requestedB = inputs.hasColorGains ? inputs.requestedColorGains[3] : 1.0f;
        if (!std::isfinite(requestedR) || requestedR <= 0.0f) {
            requestedR = 1.0f;
        }
        if (!std::isfinite(requestedG0) || requestedG0 <= 0.0f) {
            requestedG0 = 1.0f;
        }
        if (!std::isfinite(requestedG1) || requestedG1 <= 0.0f) {
            requestedG1 = 1.0f;
        }
        if (!std::isfinite(requestedB) || requestedB <= 0.0f) {
            requestedB = 1.0f;
        }
        awbGainR_ = std::clamp(requestedR, kAwbMinGain, kAwbMaxGain);
        awbGainG_ = std::clamp(std::sqrt(requestedG0 * requestedG1), kAwbMinGain, kAwbMaxGain);
        awbGainB_ = std::clamp(requestedB, kAwbMinGain, kAwbMaxGain);
        awbConvergedFrames_ = 0;
        awbState_ = ANDROID_CONTROL_AWB_STATE_INACTIVE;
    } else {
        // Transitioning into auto AWB: start searching from the current gains.
        awbConvergedFrames_ = 0;
        awbState_ = ANDROID_CONTROL_AWB_STATE_SEARCHING;
    }
    out.renderGainR = awbGainR_;
    out.renderGainG = awbGainG_;
    out.renderGainB = awbGainB_;

    // ---------------------------------------------------------------------
    // AE: adjust exposure first, then analog gain. Digital gain stays 1x.
    // ---------------------------------------------------------------------
    if (aeAuto && !inputs.aeLock) {
        if (inputs.aePrecaptureTrigger == ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_START) {
            precaptureFrames_ = 8;
        } else if (inputs.aePrecaptureTrigger == ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER_CANCEL) {
            precaptureFrames_ = 0;
        }

        const float measured = hasAny ? meanGAll : 1.0f;
        if (!aeEmaValid_) {
            aeMeasuredEma_ = measured;
            aeEmaValid_ = true;
        } else {
            // With controls written immediately after DQBUF, the next frame
            // returned after drain already reflects the new exposure/gain.
            // A moderate EMA suppresses sensor noise without adding the
            // multi-frame phase lag that caused AE oscillation.
            aeMeasuredEma_ = 0.50f * aeMeasuredEma_ + 0.50f * measured;
        }
        const float compensation =
                std::pow(2.0f, static_cast<float>(std::clamp(inputs.aeExposureCompensation, -12, 12)) / 3.0f);
        const float target =
                std::clamp(kAeTargetLinear * compensation, 0.04f, 0.50f);
        float ratio = target / std::max(aeMeasuredEma_, 0.01f);
        if (ratio > kAeMaxStep) {
            ratio = kAeMaxStep;
        } else if (ratio < kAeMinStep) {
            ratio = kAeMinStep;
        }
        const bool withinDeadband = std::fabs(ratio - 1.0f) < kAeDeadband;
        if (withinDeadband) {
            ratio = 1.0f;
        }

        const bool pendingObserved = sensor.exposureLines() == frameControls.exposureLines &&
                                     sensor.analogGain() == frameControls.analogGain;
        if (!pendingObserved) {
            // A control write is still in flight (the measured frame predates
            // it). Do not stack another adjustment; keep the pending value and
            // wait until a frame exposed with it has been measured.
            aeConvergedFrames_ = 0;
        } else if (ratio != 1.0f) {
            const auto er = sensor.exposureRange();
            const auto gr = sensor.analogGainRange();
            const int32_t oldExposure = std::max(1, frameControls.exposureLines);
            const int32_t oldGain = std::max(1, frameControls.analogGain);
            int32_t newExposure = AlignValue(static_cast<double>(oldExposure) * ratio, er);
            const double achieved = static_cast<double>(newExposure) / oldExposure;
            const double remaining = ratio / std::max(achieved, 1e-6);
            int32_t newGain = AlignValue(static_cast<double>(oldGain) * remaining, gr);
            const bool changed = newExposure != frameControls.exposureLines ||
                                 newGain != frameControls.analogGain;
            if (changed) {
                out.nextExposureLines = newExposure;
                out.nextAnalogGain = newGain;
                aeConvergedFrames_ = 0;
            } else {
                // Exposure/gain are already at their driver limits; there is
                // nothing more the loop can do for this scene.
                ++aeConvergedFrames_;
            }
        } else {
            ++aeConvergedFrames_;
        }

        if (precaptureFrames_ > 0) {
            if (aeConvergedFrames_ >= kAeConvergedFrames) {
                precaptureFrames_ = 0;
                aeState_ = ANDROID_CONTROL_AE_STATE_CONVERGED;
            } else {
                --precaptureFrames_;
                aeState_ = ANDROID_CONTROL_AE_STATE_PRECAPTURE;
            }
        } else {
            aeState_ = aeConvergedFrames_ >= kAeConvergedFrames
                               ? ANDROID_CONTROL_AE_STATE_CONVERGED
                               : ANDROID_CONTROL_AE_STATE_SEARCHING;
        }
    } else if (aeAuto && inputs.aeLock) {
        aeConvergedFrames_ = 0;
        precaptureFrames_ = 0;
        aeEmaValid_ = false;
        aeState_ = ANDROID_CONTROL_AE_STATE_LOCKED;
    } else {
        // Manual exposure/sensitivity is prepared by DirectPipeline before the
        // frame is dequeued; do not alter it here.
        aeConvergedFrames_ = 0;
        precaptureFrames_ = 0;
        aeEmaValid_ = false;
        aeState_ = ANDROID_CONTROL_AE_STATE_INACTIVE;
    }
    out.aeState = aeState_;
    out.awbState = awbState_;
    out.nextDigitalGain = kDefaultDigitalGainCode;
    return out;
}

CameraControls AutoControl::snapshotSensor(const SensorControls& sensor) const {
    CameraControls controls;
    controls.exposureLines = sensor.exposureLines();
    controls.analogGain = sensor.analogGain();
    controls.digitalGain = sensor.digitalGain();
    controls.vblank = sensor.vblank();
    controls.exposureTimeNs = sensor.exposureTimeNs(controls.exposureLines);
    controls.sensitivityIso = sensor.isoFromGains(controls.analogGain, controls.digitalGain);
    controls.frameDurationNs = sensor.frameDurationNs();
    controls.rollingShutterSkewNs =
            std::max<int64_t>(0, std::min(sensor.rollingShutterSkewNs(), controls.frameDurationNs));
    return controls;
}

CameraControls AutoControl::makeFrameControls(const CameraControls& sensorSnapshot,
                                              const ControlInputs& inputs,
                                              const Decision& decision) const {
    CameraControls controls = sensorSnapshot;
    controls.gainR = decision.renderGainR;
    controls.gainG = decision.renderGainG;
    controls.gainB = decision.renderGainB;
    controls.colorGains = {decision.renderGainR, decision.renderGainG, decision.renderGainG,
                           decision.renderGainB};
    controls.controlMode = inputs.controlMode;
    controls.aeMode = inputs.controlMode == ANDROID_CONTROL_MODE_OFF
                              ? ANDROID_CONTROL_AE_MODE_OFF
                              : inputs.aeMode;
    controls.awbMode = inputs.controlMode == ANDROID_CONTROL_MODE_OFF
                               ? ANDROID_CONTROL_AWB_MODE_OFF
                               : inputs.awbMode;
    controls.afMode = ANDROID_CONTROL_AF_MODE_OFF;
    controls.aeLock = inputs.aeLock;
    controls.awbLock = inputs.awbLock;
    controls.aePrecaptureTrigger = inputs.aePrecaptureTrigger;
    controls.afTrigger = ANDROID_CONTROL_AF_TRIGGER_IDLE;
    controls.aeTargetFpsRange = {inputs.aeTargetFpsMin, inputs.aeTargetFpsMax};
    controls.zoomRatio = inputs.zoomRatio;
    controls.aeState = decision.aeState;
    controls.awbState = decision.awbState;
    controls.afState = ANDROID_CONTROL_AF_STATE_INACTIVE;
    controls.lensState = ANDROID_LENS_STATE_STATIONARY;
    controls.flashState = ANDROID_FLASH_STATE_UNAVAILABLE;
    controls.aeExposureCompensation = inputs.aeExposureCompensation;
    controls.hasRequestId = inputs.hasRequestId;
    controls.requestId = inputs.requestId;
    controls.captureIntent = inputs.captureIntent;
    return controls;
}

IspParams AutoControl::makeIspParams(const SensorProfile& profile, const SensorControls& sensor,
                                     const Decision& decision) const {
    (void)sensor;
    IspParams params;
    params.blackLevel = profile.blackLevel;
    params.whiteLevel = profile.whiteLevel;
    params.gainR = decision.renderGainR;
    params.gainG = decision.renderGainG;
    params.gainB = decision.renderGainB;
    return params;
}

}  // namespace pvhk4
