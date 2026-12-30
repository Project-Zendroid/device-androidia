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
#include <deque>
#include <utility>

#include "AutoControl.h"
#include "CameraPipeline.h"
#include "Ipu6Capture.h"
#include "RawIsp.h"

namespace pvhk4 {

class DirectPipeline final : public CameraPipeline {
  public:
    DirectPipeline() = default;
    ~DirectPipeline() override;

    Status configure(const SensorProfile& profile, const StreamPlan& plan,
                     std::string* error) override;
    PipelineResult next(const ControlInputs& controls, int cancelFd, Frame* out,
                        std::string* error) override;
    void requestCancel() override;
    void clearCancel() override;
    void requestDrain() override;
    void stop() override;

  private:
    void recordSensorSnapshot();
    CameraControls activeSensorForSequence(uint32_t sequence);

    Ipu6Capture capture_;
    RawIsp isp_;
    AutoControl autoControl_;
    SensorProfile profile_{};
    StreamColorConfig color_{};
    CameraControls initialSensor_{};
    int32_t controlLatencySequences_ = 2;
    std::deque<std::pair<uint64_t, CameraControls>> controlHistory_;
    uint64_t lastDequeuedSequence_ = 0;
    bool haveDequeuedSequence_ = false;
    bool configured_ = false;
};

}  // namespace pvhk4
