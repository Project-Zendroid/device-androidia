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
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <aidl/android/hardware/camera/device/ICameraDeviceCallback.h>
#include <aidl/android/hardware/common/NativeHandle.h>

#include "BufferCache.h"
#include "CameraPipeline.h"
#include "Characteristics.h"
#include "CommonTypes.h"
#include "JpegWriter.h"
#include "StreamPlan.h"
#include "YuvWriter.h"

namespace pvhk4 {

using ::aidl::android::hardware::camera::device::ICameraDeviceCallback;
using ::aidl::android::hardware::common::NativeHandle;

struct JobOutput {
    int32_t streamId = -1;
    int64_t bufferId = 0;
    StreamSpec spec;
    StreamColorConfig color;
    std::shared_ptr<CachedBuffer> cached;
    int32_t acquireFd = -1;  // Owned duplicated fence, -1 if none.
};

struct CaptureJob {
    int32_t frameNumber = 0;
    ControlInputs controls{};
    Meta settings;
    int32_t crop[4] = {0, 0, 0, 0};
    std::vector<JobOutput> outputs;
};

// Imports an optional fence NativeHandle into a newly dup'ed fd.
bool ImportFenceFd(const NativeHandle& handle, int* fd, std::string* error);
// Converts an owned fd to an AIDL NativeHandle (taking ownership of fd).
NativeHandle MakeFenceHandle(int fd);

class RequestWorker {
  public:
    static constexpr size_t kMaxOutstandingJobs = 3;

    RequestWorker(std::shared_ptr<ICameraDeviceCallback> callback,
                  std::shared_ptr<const Characteristics> characteristics, BufferCache* bufferCache);
    ~RequestWorker();

    RequestWorker(const RequestWorker&) = delete;
    RequestWorker& operator=(const RequestWorker&) = delete;

    bool start(std::string* error);
    void stop();

    // Pipeline must outlive all queued jobs; callers flush before replacing.
    void setPipeline(CameraPipeline* pipeline);
    bool submit(std::shared_ptr<CaptureJob> job);
    bool isFlushing() const { return flushing_.load(); }
    size_t outstanding() const { return outstanding_.load(); }

    // Fails all queued jobs immediately, cancels the active capture if it is
    // waiting for hardware, and waits for the active job to be returned.
    bool flush();

  private:
    void workerLoop();
    void processJob(const std::shared_ptr<CaptureJob>& job);
    void failJob(const std::shared_ptr<CaptureJob>& job, bool notifyRequestError);
    void failQueuedJobs();

    void sendShutter(const CaptureJob& job, int64_t timestampNs);
    void sendError(int32_t frameNumber, int32_t streamId,
                   ::aidl::android::hardware::camera::device::ErrorCode code);
    void sendResult(::aidl::android::hardware::camera::device::CaptureResult result);
    void completeJob(const std::shared_ptr<CaptureJob>& job);

    static bool waitForFence(int fenceFd, int cancelFd, int timeoutMs);

    std::shared_ptr<ICameraDeviceCallback> callback_;
    std::shared_ptr<const Characteristics> characteristics_;
    BufferCache* bufferCache_;
    CameraPipeline* pipeline_ = nullptr;
    YuvWriter yuvWriter_;
    JpegWriter jpegWriter_;

    mutable std::mutex pipelineMutex_;
    std::mutex queueMutex_;
    std::condition_variable queueCv_;
    std::deque<std::shared_ptr<CaptureJob>> queue_;
    std::vector<std::shared_ptr<CaptureJob>> deferredFailures_;
    std::thread thread_;
    bool started_ = false;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> flushing_{false};
    std::atomic<size_t> outstanding_{0};

    std::mutex activeMutex_;
    std::condition_variable activeCv_;
    bool activeJob_ = false;

    std::mutex callbackMutex_;
    int cancelFd_ = -1;
};

}  // namespace pvhk4
