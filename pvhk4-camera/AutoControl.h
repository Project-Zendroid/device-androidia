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

#include "CommonTypes.h"
#include "SensorControls.h"
#include "SensorProfiles.h"

namespace pvhk4 {

// Small, deterministic AE/AWB controller. It intentionally has no notion of
// per-frame manual sensor guarantees: it reports what the driver accepted and
// never claims CONVERGED while the measured error is still outside the deadband.
class AutoControl {
  public:
    struct Decision {
        int32_t nextExposureLines = 0;
        int32_t nextAnalogGain = 0;
        int32_t nextDigitalGain = 1024;
        float renderGainR = 1.0f;
        float renderGainG = 1.0f;
        float renderGainB = 1.0f;
        uint8_t aeState = 0;
        uint8_t awbState = 0;
    };

    void configure(int32_t blackLevel, int32_t whiteLevel);
    void reset();

    // Computes an exposure/gain update for following frames and AWB gains for
    // the frame currently being rendered, using the driver ranges from sensor.
    Decision process(const ControlInputs& inputs, const RawStats& stats,
                     const SensorControls& sensor, const CameraControls& frameControls);

    // Snapshot of the sensor driver controls currently committed.
    CameraControls snapshotSensor(const SensorControls& sensor) const;

    // Snapshot of the controls that produced the captured frame. The AWB gains
    // in Decision are applied to that same frame by the software ISP.
    CameraControls makeFrameControls(const CameraControls& sensorSnapshot,
                                     const ControlInputs& inputs, const Decision& decision) const;

    IspParams makeIspParams(const SensorProfile& profile, const SensorControls& sensor,
                            const Decision& decision) const;

    // Manual-control preparation helper.
    static bool requestIsManual(const ControlInputs& inputs);

  private:
    static int32_t AlignValue(double value, const V4l2ControlRange& range);

    int32_t blackLevel_ = 64;
    int32_t whiteLevel_ = 1023;
    float aeMeasuredEma_ = 0.0f;
    bool aeEmaValid_ = false;
    float awbGainR_ = 1.0f;
    float awbGainG_ = 1.0f;
    float awbGainB_ = 1.0f;
    int aeConvergedFrames_ = 0;
    int awbConvergedFrames_ = 0;
    int precaptureFrames_ = 0;
    uint8_t aeState_ = 0;   // ANDROID_CONTROL_AE_STATE_INACTIVE
    uint8_t awbState_ = 0;  // ANDROID_CONTROL_AWB_STATE_INACTIVE
};

}  // namespace pvhk4
