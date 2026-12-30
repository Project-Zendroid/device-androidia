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

#include "DirectPipeline.h"

#include <algorithm>
#include <cmath>
#include <log/log.h>
#include <system/camera_metadata.h>

namespace pvhk4 {

DirectPipeline::~DirectPipeline() {
    stop();
}

Status DirectPipeline::configure(const SensorProfile& profile, const StreamPlan& plan,
                                 std::string* error) {
    stop();
    if (plan.mode == nullptr) {
        if (error != nullptr) {
            *error = "stream plan has no sensor mode";
        }
        return Status::INTERNAL_ERROR;
    }
    profile_ = profile;
    color_ = plan.color;
    if (!capture_.configure(profile_, *plan.mode, error)) {
        stop();
        return Status::INTERNAL_ERROR;
    }
    controlLatencySequences_ = std::max(1, plan.mode->controlLatencySequences);
    autoControl_.configure(profile_.blackLevel, profile_.whiteLevel);
    initialSensor_ = autoControl_.snapshotSensor(capture_.sensor());
    controlHistory_.clear();
    controlHistory_.emplace_back(0, initialSensor_);
    lastDequeuedSequence_ = 0;
    haveDequeuedSequence_ = false;
    configured_ = true;
    return Status::OK;
}

void DirectPipeline::recordSensorSnapshot() {
    const uint64_t baseSequence = haveDequeuedSequence_ ? lastDequeuedSequence_ : 0;
    // Controls written after DQBUF N take effect after a per-sensor/mode
    // number of V4L2 sequences (measured on PVHK4: front binned N+2, the
    // other three modes N+3). Keep snapshots keyed by the sequence they
    // actually affect so reported exposure/gain match the rendered frame.
    const uint64_t effectiveSequence = baseSequence + controlLatencySequences_;
    CameraControls snapshot = autoControl_.snapshotSensor(capture_.sensor());
    if (!controlHistory_.empty() && controlHistory_.back().first == effectiveSequence) {
        controlHistory_.back().second = snapshot;
    } else {
        controlHistory_.emplace_back(effectiveSequence, snapshot);
    }
}

CameraControls DirectPipeline::activeSensorForSequence(uint32_t sequence) {
    while (controlHistory_.size() > 1 && controlHistory_[1].first <= sequence) {
        controlHistory_.pop_front();
    }
    if (!controlHistory_.empty() && controlHistory_.front().first <= sequence) {
        return controlHistory_.front().second;
    }
    return initialSensor_;
}

PipelineResult DirectPipeline::next(const ControlInputs& controls, int cancelFd, Frame* out,
                                    std::string* error) {
    if (out == nullptr) {
        if (error != nullptr) {
            *error = "null frame output";
        }
        return PipelineResult::kError;
    }
    *out = Frame{};
    if (!configured_) {
        if (error != nullptr) {
            *error = "pipeline is not configured";
        }
        return PipelineResult::kError;
    }

    Ipu6Capture::DequeuedRaw raw;
    const Ipu6Capture::DequeueStatus status = capture_.dequeue(cancelFd, 1500, &raw, error);
    if (status == Ipu6Capture::DequeueStatus::kCanceled) {
        return PipelineResult::kCanceled;
    }
    if (status == Ipu6Capture::DequeueStatus::kTimeout) {
        return PipelineResult::kTimeout;
    }
    if (status != Ipu6Capture::DequeueStatus::kOk) {
        return PipelineResult::kError;
    }

    lastDequeuedSequence_ = raw.view().sequence;
    haveDequeuedSequence_ = true;
    const CameraControls activeSensor = activeSensorForSequence(raw.view().sequence);

    RawStats stats;
    if (!isp_.analyze(raw.view(), profile_.blackLevel, profile_.whiteLevel, &stats, error)) {
        return PipelineResult::kError;
    }

    AutoControl::Decision decision =
            autoControl_.process(controls, stats, capture_.sensor(), activeSensor);

    // Program the next-frame sensor controls immediately after DQBUF. Waiting
    // for the full-resolution software ISP first would let the sensor latch
    // several frames with the previous exposure/gain while the CPU is busy;
    // that creates a variable control-to-measurement delay and makes AE
    // oscillate. With the write happening right after DQBUF N, pvhk4 applies
    // the controls starting at sequence N+2.
    const SensorControls& sensor = capture_.sensor();
    const int32_t prevExposure = sensor.exposureLines();
    const int32_t prevGain = sensor.analogGain();
    const int32_t prevDigital = sensor.digitalGain();
    if (decision.nextExposureLines != prevExposure ||
        decision.nextAnalogGain != prevGain ||
        decision.nextDigitalGain != prevDigital) {
        std::string ctrlError;
        const bool applied = capture_.applySensorControls(
                decision.nextExposureLines, decision.nextAnalogGain, decision.nextDigitalGain,
                &ctrlError);
        // Even a partial driver write changes the controls for upcoming frames;
        // keep the sequence history synchronized with the readback state.
        if (!applied) {
            ALOGW("pvhk4.camera: failed to apply next-frame sensor controls: %s",
                  ctrlError.c_str());
        }
        if (sensor.exposureLines() != prevExposure || sensor.analogGain() != prevGain ||
            sensor.digitalGain() != prevDigital) {
            recordSensorSnapshot();
        }
    }

    ALOGV("pvhk4.camera: %s seq=%u meanGAll=%.2f active=%d/%d committed=%d/%d next=%d/%d ae=%u awb=%u",
          profile_.displayName, raw.view().sequence, stats.meanGAll, activeSensor.exposureLines,
          activeSensor.analogGain, sensor.exposureLines(), sensor.analogGain(),
          decision.nextExposureLines, decision.nextAnalogGain, decision.aeState, decision.awbState);

    IspParams params = autoControl_.makeIspParams(profile_, sensor, decision);
    params.bt709 = color_.bt709;
    params.fullRange = color_.fullRange;

    Frame frame;
    frame.rawWidth = raw.view().width;
    frame.rawHeight = raw.view().height;
    frame.sequence = raw.view().sequence;
    frame.timestampNs = raw.view().timestampNs;
    // Snapshot the controls that actually exposed this frame before applying
    // the next-frame update. AWB gains in decision were used for this render.
    frame.controls = autoControl_.makeFrameControls(activeSensor, controls, decision);

    if (!isp_.render(raw.view(), params, &frame.image, error)) {
        return PipelineResult::kError;
    }

    // The RAW buffer is no longer needed; return it before any output work.
    if (!raw.release(error)) {
        return PipelineResult::kError;
    }

    *out = std::move(frame);
    return PipelineResult::kOk;
}

void DirectPipeline::requestCancel() {
    capture_.requestCancel();
}

void DirectPipeline::clearCancel() {
    capture_.clearCancel();
}

void DirectPipeline::requestDrain() {
    capture_.requestDrain();
}

void DirectPipeline::stop() {
    capture_.stop();
    autoControl_.reset();
    controlHistory_.clear();
    lastDequeuedSequence_ = 0;
    haveDequeuedSequence_ = false;
    configured_ = false;
}

}  // namespace pvhk4
