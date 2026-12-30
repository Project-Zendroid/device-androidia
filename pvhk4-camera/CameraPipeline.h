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

#include "CommonTypes.h"
#include "SensorProfiles.h"
#include "StreamPlan.h"

namespace pvhk4 {

enum class PipelineResult {
    kOk,
    kCanceled,
    kTimeout,
    kError,
};

// Back-end boundary: Provider/Device/Session only know about this interface.
// A future libcamera backend can replace DirectPipeline without changing the
// Camera2-facing HAL code.
class CameraPipeline {
  public:
    virtual ~CameraPipeline() = default;

    virtual Status configure(const SensorProfile& profile, const StreamPlan& plan,
                             std::string* error) = 0;

    // Applies request controls that must take effect before exposure (manual
    // mode) and produces one self-owned I420 frame with timestamp and actual
    // control values. cancelFd may be -1.
    virtual PipelineResult next(const ControlInputs& controls, int cancelFd, Frame* out,
                                std::string* error) = 0;

    virtual void requestCancel() = 0;
    virtual void clearCancel() = 0;
    virtual void requestDrain() = 0;
    virtual void stop() = 0;
};

}  // namespace pvhk4
