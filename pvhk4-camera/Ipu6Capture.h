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

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include <linux/videodev2.h>

#include "CommonTypes.h"
#include "MediaGraph.h"
#include "SensorControls.h"

namespace pvhk4 {

class Ipu6Capture {
  public:
    enum class DequeueStatus {
        kOk,
        kCanceled,
        kTimeout,
        kError,
    };

    class DequeuedRaw {
      public:
        DequeuedRaw() = default;
        DequeuedRaw(Ipu6Capture* owner, uint32_t index, RawFrameView view)
            : owner_(owner), index_(index), view_(view) {}
        DequeuedRaw(const DequeuedRaw&) = delete;
        DequeuedRaw& operator=(const DequeuedRaw&) = delete;
        DequeuedRaw(DequeuedRaw&& other) noexcept;
        DequeuedRaw& operator=(DequeuedRaw&& other) noexcept;
        ~DequeuedRaw();

        const RawFrameView& view() const { return view_; }
        bool valid() const { return owner_ != nullptr; }
        // Requeues the V4L2 buffer early (after copying/ISP). Idempotent.
        bool release(std::string* error = nullptr);

      private:
        Ipu6Capture* owner_ = nullptr;
        uint32_t index_ = 0;
        RawFrameView view_{};
    };

    Ipu6Capture() = default;
    ~Ipu6Capture();

    Ipu6Capture(const Ipu6Capture&) = delete;
    Ipu6Capture& operator=(const Ipu6Capture&) = delete;

    // Opens the media graph, configures sensor/CSI/video formats and queues
    // four MMAP buffers. Does not start streaming.
    bool configure(const SensorProfile& profile, const SensorMode& mode, std::string* error);

    // Starts STREAMON. Idempotent. Called lazily by the first dequeue.
    bool start(std::string* error);

    // Waits for a validated raw frame. cancelFd may be -1. Caller owns the
    // returned DequeuedRaw object and must release or destroy it exactly once.
    DequeueStatus dequeue(int cancelFd, int timeoutMs, DequeuedRaw* out, std::string* error);

    bool requeue(uint32_t index, std::string* error);

    bool applySensorControls(int32_t exposureLines, int32_t analogGain, int32_t digitalGain,
                             std::string* error);
    bool setFrameDurationNs(int64_t durationNs, std::string* error);
    const SensorControls& sensor() const { return sensor_; }
    const SensorProfile& profile() const { return profile_; }
    const SensorMode& mode() const { return mode_; }

    // Used by flush/close from another thread to interrupt poll().
    void requestCancel();
    void clearCancel();
    bool isCanceled() const { return cancelRequested_.load(); }

    // Marks the next dequeue to drain already completed V4L2 buffers first.
    void requestDrain();

    // Stops streaming, unmaps and frees buffers, restores the media link and
    // closes all fds. Idempotent and safe after partial configure failure.
    void stop();

    bool configured() const { return configured_; }
    bool streaming() const { return streaming_; }

  private:
    struct Buffer {
        void* addr = nullptr;
        size_t length = 0;
        bool dequeued = false;
    };

    bool drainReadyBuffers();
    bool requeueLocked(uint32_t index, std::string* error);

    MediaGraph graph_;
    SensorControls sensor_;
    SensorProfile profile_{};
    SensorMode mode_{};

    v4l2_pix_format pixFormat_{};
    std::vector<Buffer> buffers_;
    uint32_t queueCount_ = 0;
    int cancelEventFd_ = -1;
    std::atomic<bool> cancelRequested_{false};

    bool configured_ = false;
    bool streaming_ = false;
    bool haveLastFrame_ = false;
    std::atomic<bool> drainRequested_{false};
    int64_t lastFrameSteadyMs_ = 0;
    uint32_t lastSequence_ = 0;
    uint32_t sequenceJumps_ = 0;
    bool haveSequence_ = false;
    uint32_t dropFramesRemaining_ = 0;
};

}  // namespace pvhk4
