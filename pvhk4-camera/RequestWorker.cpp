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

#include "RequestWorker.h"

#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <log/log.h>

#include <aidlcommonsupport/NativeHandle.h>
#include <sync/sync.h>

#include <aidl/android/hardware/camera/device/BufferStatus.h>
#include <aidl/android/hardware/camera/device/CaptureResult.h>
#include <aidl/android/hardware/camera/device/ErrorCode.h>
#include <aidl/android/hardware/camera/device/ErrorMsg.h>
#include <aidl/android/hardware/camera/device/NotifyMsg.h>
#include <aidl/android/hardware/camera/device/ShutterMsg.h>
#include <aidl/android/hardware/camera/device/StreamBuffer.h>

namespace pvhk4 {
namespace {

using ::aidl::android::hardware::camera::device::BufferStatus;
using ::aidl::android::hardware::camera::device::CaptureResult;
using ::aidl::android::hardware::camera::device::ErrorCode;
using ::aidl::android::hardware::camera::device::ErrorMsg;
using ::aidl::android::hardware::camera::device::NotifyMsg;
using ::aidl::android::hardware::camera::device::ShutterMsg;
using ::aidl::android::hardware::camera::device::StreamBuffer;
using ::aidl::android::hardware::graphics::common::BufferUsage;

void DrainEventFd(int fd) {
    if (fd < 0) {
        return;
    }
    uint64_t value = 0;
    while (::read(fd, &value, sizeof(value)) > 0) {
    }
}

}  // namespace

bool ImportFenceFd(const NativeHandle& handle, int* fd, std::string* error) {
    if (fd == nullptr) {
        if (error != nullptr) {
            *error = "null fence fd output";
        }
        return false;
    }
    *fd = -1;
    if (::android::isAidlNativeHandleEmpty(handle)) {
        return true;
    }
    native_handle_t* native = ::android::makeFromAidl(handle);
    if (native == nullptr) {
        if (error != nullptr) {
            *error = "failed to create native fence handle";
        }
        return false;
    }
    ::android::hardware::camera::common::helper::HandleImporter importer;
    const bool ok = importer.importFence(native, *fd);
    native_handle_delete(native);
    if (!ok) {
        if (error != nullptr) {
            *error = "invalid acquire fence handle";
        }
        *fd = -1;
    }
    return ok;
}

NativeHandle MakeFenceHandle(int fd) {
    NativeHandle handle;
    if (fd >= 0) {
        handle.fds.resize(1);
        handle.fds[0].set(fd);
    }
    return handle;
}

RequestWorker::RequestWorker(std::shared_ptr<ICameraDeviceCallback> callback,
                             std::shared_ptr<const Characteristics> characteristics,
                             BufferCache* bufferCache)
    : callback_(std::move(callback)),
      characteristics_(std::move(characteristics)),
      bufferCache_(bufferCache) {}

RequestWorker::~RequestWorker() {
    stop();
}

bool RequestWorker::start(std::string* error) {
    if (started_) {
        return true;
    }
    if (callback_ == nullptr || !characteristics_ || bufferCache_ == nullptr) {
        if (error != nullptr) {
            *error = "request worker has invalid dependencies";
        }
        return false;
    }
    cancelFd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (cancelFd_ < 0) {
        if (error != nullptr) {
            *error = "failed to create request cancel eventfd";
        }
        return false;
    }
    stopping_.store(false);
    flushing_.store(false);
    outstanding_.store(0);
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        queue_.clear();
        deferredFailures_.clear();
    }
    {
        std::lock_guard<std::mutex> lock(activeMutex_);
        activeJob_ = false;
    }
    thread_ = std::thread(&RequestWorker::workerLoop, this);
    started_ = true;
    return true;
}

void RequestWorker::setPipeline(CameraPipeline* pipeline) {
    std::lock_guard<std::mutex> lock(pipelineMutex_);
    pipeline_ = pipeline;
}

void RequestWorker::stop() {
    if (!started_ && thread_.joinable() == false) {
        if (cancelFd_ >= 0) {
            ::close(cancelFd_);
            cancelFd_ = -1;
        }
        return;
    }
    stopping_.store(true);
    flushing_.store(true);
    if (cancelFd_ >= 0) {
        const uint64_t one = 1;
        ssize_t unused = ::write(cancelFd_, &one, sizeof(one));
        (void)unused;
    }
    {
        std::lock_guard<std::mutex> lock(pipelineMutex_);
        if (pipeline_ != nullptr) {
            pipeline_->requestCancel();
        }
    }
    queueCv_.notify_all();
    failQueuedJobs();
    if (thread_.joinable()) {
        thread_.join();
    }
    if (cancelFd_ >= 0) {
        ::close(cancelFd_);
        cancelFd_ = -1;
    }
    started_ = false;
    flushing_.store(false);
    stopping_.store(false);
}

bool RequestWorker::submit(std::shared_ptr<CaptureJob> job) {
    if (!job || stopping_.load()) {
        return false;
    }
    size_t current = outstanding_.load();
    while (current < kMaxOutstandingJobs) {
        if (outstanding_.compare_exchange_weak(current, current + 1)) {
            std::lock_guard<std::mutex> lock(queueMutex_);
            if (stopping_.load()) {
                outstanding_.fetch_sub(1);
                return false;
            }
            if (flushing_.load()) {
                // Keep submission lock-free of callbacks. flush() drains this
                // list before it returns.
                deferredFailures_.push_back(std::move(job));
            } else {
                queue_.push_back(std::move(job));
                queueCv_.notify_one();
            }
            return true;
        }
    }
    return false;
}

void RequestWorker::failQueuedJobs() {
    std::vector<std::shared_ptr<CaptureJob>> local;
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        while (!queue_.empty()) {
            local.push_back(std::move(queue_.front()));
            queue_.pop_front();
        }
        local.insert(local.end(), deferredFailures_.begin(), deferredFailures_.end());
        deferredFailures_.clear();
    }
    for (auto& job : local) {
        failJob(job, /*notifyRequestError=*/true);
    }
}

bool RequestWorker::flush() {
    if (stopping_.load()) {
        return false;
    }
    if (!started_) {
        return true;
    }
    {
        std::lock_guard<std::mutex> lock(queueMutex_);
        flushing_.store(true);
    }
    if (cancelFd_ >= 0) {
        const uint64_t one = 1;
        ssize_t unused = ::write(cancelFd_, &one, sizeof(one));
        (void)unused;
    }
    {
        std::lock_guard<std::mutex> lock(pipelineMutex_);
        if (pipeline_ != nullptr) {
            pipeline_->requestCancel();
        }
    }
    failQueuedJobs();
    {
        std::unique_lock<std::mutex> lock(activeMutex_);
        if (!activeCv_.wait_for(lock, std::chrono::milliseconds(1000),
                                [&] { return !activeJob_; })) {
            ALOGE("pvhk4.camera: flush timed out waiting for active capture");
            // Preserve cancellation. The session must be closed before its
            // worker or pipeline can be released.
            stopping_.store(true);
            queueCv_.notify_all();
            return false;
        }
    }
    DrainEventFd(cancelFd_);
    {
        std::lock_guard<std::mutex> lock(pipelineMutex_);
        if (pipeline_ != nullptr) {
            pipeline_->clearCancel();
            pipeline_->requestDrain();
        }
    }
    // Drain any requests submitted while flush was in progress, then reopen
    // normal acceptance atomically with respect to submit().
    while (true) {
        std::vector<std::shared_ptr<CaptureJob>> local;
        {
            std::lock_guard<std::mutex> lock(queueMutex_);
            local.swap(deferredFailures_);
            if (local.empty()) {
                flushing_.store(false);
                break;
            }
        }
        for (auto& job : local) {
            failJob(job, /*notifyRequestError=*/true);
        }
    }
    return true;
}

void RequestWorker::workerLoop() {
    while (true) {
        std::shared_ptr<CaptureJob> job;
        {
            std::unique_lock<std::mutex> lock(queueMutex_);
            queueCv_.wait(lock, [&] { return stopping_.load() || !queue_.empty(); });
            if (stopping_.load() && queue_.empty()) {
                break;
            }
            if (queue_.empty()) {
                continue;
            }
            job = queue_.front();
            queue_.pop_front();
            std::lock_guard<std::mutex> activeLock(activeMutex_);
            activeJob_ = true;
        }
        if (stopping_.load() || flushing_.load()) {
            failJob(job, /*notifyRequestError=*/true);
        } else {
            processJob(job);
        }
        {
            std::lock_guard<std::mutex> lock(activeMutex_);
            activeJob_ = false;
        }
        activeCv_.notify_all();
    }
    failQueuedJobs();
}

void RequestWorker::completeJob(const std::shared_ptr<CaptureJob>& job) {
    (void)job;
    const size_t previous = outstanding_.fetch_sub(1);
    if (previous == 0) {
        outstanding_.store(0);
    }
}

void RequestWorker::sendShutter(const CaptureJob& job, int64_t timestampNs) {
    ShutterMsg shutter;
    shutter.frameNumber = job.frameNumber;
    shutter.timestamp = timestampNs;
    shutter.readoutTimestamp = 0;
    NotifyMsg msg;
    msg.set<NotifyMsg::Tag::shutter>(shutter);
    std::vector<NotifyMsg> msgs;
    msgs.push_back(msg);
    std::lock_guard<std::mutex> lock(callbackMutex_);
    callback_->notify(msgs);
}

void RequestWorker::sendError(int32_t frameNumber, int32_t streamId, ErrorCode code) {
    ErrorMsg error;
    error.frameNumber = frameNumber;
    error.errorStreamId = streamId;
    error.errorCode = code;
    NotifyMsg msg;
    msg.set<NotifyMsg::Tag::error>(error);
    std::vector<NotifyMsg> msgs;
    msgs.push_back(msg);
    std::lock_guard<std::mutex> lock(callbackMutex_);
    callback_->notify(msgs);
}

void RequestWorker::sendResult(CaptureResult result) {
    std::vector<CaptureResult> results;
    results.push_back(std::move(result));
    std::lock_guard<std::mutex> lock(callbackMutex_);
    callback_->processCaptureResult(results);
}

bool RequestWorker::waitForFence(int fenceFd, int cancelFd, int timeoutMs) {
    if (fenceFd < 0) {
        return true;
    }
    const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(1, timeoutMs));
    while (true) {
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            return false;
        }
        const int remainingMs = static_cast<int>(
                std::max<int64_t>(1, std::chrono::duration_cast<std::chrono::milliseconds>(
                                            deadline - now)
                                            .count()));
        pollfd fds[2]{};
        fds[0] = {.fd = fenceFd, .events = POLLIN, .revents = 0};
        nfds_t count = 1;
        if (cancelFd >= 0) {
            fds[1] = {.fd = cancelFd, .events = POLLIN, .revents = 0};
            count = 2;
        }
        const int ready = ::poll(fds, count, remainingMs);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            return false;
        }
        if (ready == 0) {
            continue;
        }
        if (count == 2 && (fds[1].revents & POLLIN)) {
            return false;
        }
        if (fds[0].revents & POLLNVAL) {
            return false;
        }
        if (fds[0].revents & (POLLIN | POLLERR | POLLHUP)) {
            return ::sync_wait(fenceFd, 0) == 0;
        }
    }
}

void RequestWorker::failJob(const std::shared_ptr<CaptureJob>& job, bool notifyRequestError) {
    if (!job) {
        return;
    }
    CaptureResult result;
    result.frameNumber = job->frameNumber;
    result.partialResult = 0;
    result.inputBuffer.streamId = -1;
    result.inputBuffer.bufferId = 0;
    for (JobOutput& output : job->outputs) {
        StreamBuffer buffer;
        buffer.streamId = output.streamId;
        buffer.bufferId = output.bufferId;
        buffer.status = BufferStatus::ERROR;
        if (output.acquireFd >= 0) {
            buffer.releaseFence = MakeFenceHandle(output.acquireFd);
            output.acquireFd = -1;
        }
        result.outputBuffers.push_back(std::move(buffer));
        if (output.cached) {
            output.cached->release();
            output.cached.reset();
        }
    }
    // Release the in-flight slot before the client sees the final callback;
    // CameraService may immediately submit the next request from the callback
    // context, before this worker thread returns to its loop.
    completeJob(job);
    if (notifyRequestError) {
        sendError(job->frameNumber, -1, ErrorCode::ERROR_REQUEST);
    }
    sendResult(std::move(result));
}

void RequestWorker::processJob(const std::shared_ptr<CaptureJob>& job) {
    if (!job || job->outputs.empty()) {
        failJob(job, true);
        return;
    }
    CameraPipeline* pipeline = nullptr;
    {
        std::lock_guard<std::mutex> lock(pipelineMutex_);
        pipeline = pipeline_;
    }
    if (pipeline == nullptr) {
        failJob(job, true);
        return;
    }

    Frame frame;
    std::string error;
    const PipelineResult pipeResult = pipeline->next(job->controls, cancelFd_, &frame, &error);
    if (pipeResult != PipelineResult::kOk) {
        if (pipeResult != PipelineResult::kCanceled) {
            ALOGE("pvhk4.camera: capture frame %d failed: %s", job->frameNumber, error.c_str());
        }
        failJob(job, true);
        return;
    }

    sendShutter(*job, frame.timestampNs);

    CaptureResult captureResult;
    captureResult.frameNumber = job->frameNumber;
    captureResult.inputBuffer.streamId = -1;
    captureResult.inputBuffer.bufferId = 0;
    bool metadataOk = false;
    WireMeta resultMeta;
    metadataOk = characteristics_->makeResultMetadata(frame.controls, job->crop, frame.timestampNs,
                                                       &resultMeta);
    if (metadataOk) {
        captureResult.result = std::move(resultMeta);
        captureResult.fmqResultSize = 0;
        captureResult.partialResult = 1;
    }

    const uint32_t activeW = characteristics_->profile().pixelArrayWidth;
    const uint32_t activeH = characteristics_->profile().pixelArrayHeight;
    int succeededStreams = 0;
    std::vector<int32_t> failedStreamIds;

    for (JobOutput& output : job->outputs) {
        StreamBuffer buffer;
        buffer.streamId = output.streamId;
        buffer.bufferId = output.bufferId;
        buffer.status = BufferStatus::ERROR;
        const StreamSpec& spec = output.spec;
        const uint64_t lockUsage =
                spec.usage | static_cast<uint64_t>(BufferUsage::CPU_WRITE_OFTEN);

        bool prepared = true;
        if (spec.isBlob) {
            if (spec.width <= 0 || spec.height <= 0 ||
                static_cast<size_t>(spec.bufferSize) == 0) {
                prepared = false;
                error = "invalid BLOB stream dimensions/capacity";
            } else if (!jpegWriter_.prepare(
                               frame.image, characteristics_->profile(), activeW, activeH,
                               job->crop[0], job->crop[1], job->crop[2], job->crop[3],
                               static_cast<uint32_t>(spec.width),
                               static_cast<uint32_t>(spec.height), job->controls, frame.controls,
                               characteristics_->metadata(), job->settings, output.color,
                               static_cast<size_t>(spec.bufferSize), &error)) {
                prepared = false;
            }
        }

        if (prepared) {
            if (output.acquireFd >= 0) {
                if (!waitForFence(output.acquireFd, cancelFd_, 500)) {
                    prepared = false;
                    error = "acquire fence wait failed";
                } else {
                    ::close(output.acquireFd);
                    output.acquireFd = -1;
                }
            }
        }
        if (prepared) {
            int32_t releaseFence = -1;
            bool written = false;
            if (spec.isBlob) {
                written = jpegWriter_.writeToBuffer(output.cached->handle, lockUsage,
                                                    static_cast<size_t>(spec.bufferSize),
                                                    &releaseFence, &error);
            } else {
                written = yuvWriter_.writeYuv420(
                        output.cached->handle, lockUsage, frame.image, activeW, activeH,
                        job->crop[0], job->crop[1], job->crop[2], job->crop[3],
                        static_cast<uint32_t>(spec.width), static_cast<uint32_t>(spec.height),
                        &releaseFence, &error);
            }
            if (written) {
                buffer.status = BufferStatus::OK;
                buffer.releaseFence = MakeFenceHandle(releaseFence);
                ++succeededStreams;
            } else {
                ALOGE("pvhk4.camera: output stream %d write failed: %s", output.streamId,
                      error.c_str());
                if (releaseFence >= 0) {
                    ::close(releaseFence);
                }
                buffer.status = BufferStatus::ERROR;
                failedStreamIds.push_back(output.streamId);
            }
        } else {
            if (!flushing_.load() && !stopping_.load()) {
                ALOGE("pvhk4.camera: output stream %d prepare failed: %s", output.streamId,
                      error.c_str());
            }
            buffer.status = BufferStatus::ERROR;
            failedStreamIds.push_back(output.streamId);
        }

        if (buffer.status == BufferStatus::ERROR && output.acquireFd >= 0) {
            buffer.releaseFence = MakeFenceHandle(output.acquireFd);
            output.acquireFd = -1;
        }

        captureResult.outputBuffers.push_back(std::move(buffer));
        if (output.cached) {
            output.cached->release();
            output.cached.reset();
        }
    }

    if (succeededStreams == 0) {
        captureResult.result.metadata.clear();
        captureResult.partialResult = 0;
        for (StreamBuffer& buffer : captureResult.outputBuffers) {
            buffer.status = BufferStatus::ERROR;
        }
    }
    // Release the in-flight slot before any final notification/callback.
    completeJob(job);
    if (succeededStreams == 0) {
        sendError(job->frameNumber, -1, ErrorCode::ERROR_REQUEST);
    } else {
        if (!metadataOk) {
            sendError(job->frameNumber, -1, ErrorCode::ERROR_RESULT);
        }
        for (const int32_t streamId : failedStreamIds) {
            sendError(job->frameNumber, streamId, ErrorCode::ERROR_BUFFER);
        }
    }
    sendResult(std::move(captureResult));
}

}  // namespace pvhk4
