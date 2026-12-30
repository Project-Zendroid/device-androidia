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

#include "CameraSession.h"

#include <set>
#include <system/camera_metadata.h>
#include <unistd.h>

#include <log/log.h>

#include <aidl/android/hardware/camera/device/BufferStatus.h>
#include <aidl/android/hardware/camera/device/ConfigureStreamsRet.h>
#include <aidl/android/hardware/camera/device/HalStream.h>
#include <aidl/android/hardware/camera/device/StreamBuffer.h>
#include <aidl/android/hardware/graphics/common/BufferUsage.h>

#include "MetadataUtils.h"

namespace pvhk4 {
namespace {

using ::aidl::android::hardware::camera::device::BufferStatus;
using ::aidl::android::hardware::camera::device::CaptureRequest;
using ::aidl::android::hardware::camera::device::HalStream;
using ::aidl::android::hardware::camera::device::RequestTemplate;
using ::aidl::android::hardware::camera::device::StreamBuffer;
using ::aidl::android::hardware::graphics::common::BufferUsage;

constexpr size_t kQueueSize = 256 * 1024;
constexpr size_t kMaxMetadataBytes = 512 * 1024;

ndk::ScopedAStatus FromStatus(Status status) {
    return status == Status::OK
                   ? ndk::ScopedAStatus::ok()
                   : ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(status));
}

void ReleaseJobOutputs(std::vector<JobOutput>* outputs) {
    if (outputs == nullptr) {
        return;
    }
    for (JobOutput& output : *outputs) {
        if (output.acquireFd >= 0) {
            ::close(output.acquireFd);
            output.acquireFd = -1;
        }
        if (output.cached) {
            output.cached->release();
            output.cached.reset();
        }
    }
    outputs->clear();
}

}  // namespace

CameraSession::CameraSession(std::shared_ptr<Provider> provider,
                             std::shared_ptr<const Characteristics> characteristics,
                             std::shared_ptr<LeaseToken> lease,
                             std::shared_ptr<ICameraDeviceCallback> callback)
    : provider_(std::move(provider)),
      characteristics_(std::move(characteristics)),
      lease_(std::move(lease)),
      callback_(std::move(callback)),
      pipeline_(std::make_unique<DirectPipeline>()),
      worker_(std::make_unique<RequestWorker>(callback_, characteristics_, &bufferCache_)),
      requestQueue_(kQueueSize),
      resultQueue_(kQueueSize) {
    if (!requestQueue_.isValid() || !resultQueue_.isValid()) {
        ALOGE("pvhk4.camera: failed to allocate FMQ metadata queues");
        return;
    }
    std::string error;
    if (!worker_->start(&error)) {
        ALOGE("pvhk4.camera: failed to start request worker: %s", error.c_str());
        return;
    }
    worker_->setPipeline(pipeline_.get());
    valid_ = true;
}

CameraSession::~CameraSession() {
    closeInternal();
}

void CameraSession::closeInternal() {
    std::lock_guard<std::mutex> interfaceLock(interfaceMutex_);
    {
        std::lock_guard<std::mutex> requestLock(requestMutex_);
        std::lock_guard<std::mutex> stateLock(stateMutex_);
        if (closed_.load()) {
            return;
        }
        closed_.store(true);
        configured_ = false;
        plan_ = StreamPlan{};
        firstRequest_ = true;
        hasLastSettings_ = false;
        lastSettings_.clear();
    }
    if (worker_) {
        worker_->stop();
    }
    if (pipeline_) {
        pipeline_->stop();
    }
    bufferCache_.freeAll();
    lease_.reset();
    callback_.reset();
}

ndk::ScopedAStatus CameraSession::close() {
    closeInternal();
    return FromStatus(Status::OK);
}

Status CameraSession::configureStreamsInternal(
        const ::aidl::android::hardware::camera::device::StreamConfiguration& config,
        std::vector<HalStream>* out) {
    if (out == nullptr) {
        return Status::ILLEGAL_ARGUMENT;
    }
    out->clear();
    if (closed_.load() || !characteristics_ || !valid_) {
        return Status::INTERNAL_ERROR;
    }
    StreamPlan newPlan;
    std::string error;
    const Status buildStatus = StreamPlan::build(characteristics_->profile(), config,
                                                 /*forConfigure=*/true,
                                                 /*withSessionSettings=*/true, &newPlan, &error);
    if (buildStatus != Status::OK) {
        ALOGW("pvhk4.camera: configureStreams rejected: %s", error.c_str());
        return Status::ILLEGAL_ARGUMENT;
    }

    std::lock_guard<std::mutex> interfaceLock(interfaceMutex_);
    StreamPlan oldPlan;
    {
        std::lock_guard<std::mutex> requestLock(requestMutex_);
        std::lock_guard<std::mutex> stateLock(stateMutex_);
        if (closed_.load()) {
            return Status::INTERNAL_ERROR;
        }
        oldPlan = plan_;
        // Reject new capture requests while the pipeline is being replaced.
        configured_ = false;
        plan_ = StreamPlan{};
        firstRequest_ = true;
        hasLastSettings_ = false;
        lastSettings_.clear();
    }

    if (!worker_->flush()) {
        return Status::INTERNAL_ERROR;
    }
    const Status pipelineStatus =
            pipeline_->configure(characteristics_->profile(), newPlan, &error);
    if (pipelineStatus != Status::OK) {
        ALOGE("pvhk4.camera: pipeline configure failed: %s", error.c_str());
        {
            std::lock_guard<std::mutex> requestLock(requestMutex_);
            std::lock_guard<std::mutex> stateLock(stateMutex_);
            configured_ = false;
            plan_ = StreamPlan{};
        }
        bufferCache_.freeAll();
        return Status::INTERNAL_ERROR;
    }

    // Retain buffer caches for streams whose configuration did not change.
    std::set<int32_t> keepIds;
    for (const StreamSpec& oldStream : oldPlan.streams) {
        const StreamSpec* replacement = newPlan.findStream(oldStream.id);
        if (replacement != nullptr && replacement->width == oldStream.width &&
            replacement->height == oldStream.height &&
            replacement->requestedFormat == oldStream.requestedFormat &&
            replacement->overrideFormat == oldStream.overrideFormat &&
            replacement->dataSpace == oldStream.dataSpace &&
            replacement->usage == oldStream.usage &&
            replacement->bufferSize == oldStream.bufferSize) {
            keepIds.insert(oldStream.id);
        }
    }
    for (const StreamSpec& oldStream : oldPlan.streams) {
        if (keepIds.count(oldStream.id) == 0) {
            bufferCache_.removeStream(oldStream.id);
        }
    }

    {
        std::lock_guard<std::mutex> requestLock(requestMutex_);
        std::lock_guard<std::mutex> stateLock(stateMutex_);
        plan_ = newPlan;
        configured_ = true;
        firstRequest_ = true;
        hasLastSettings_ = false;
        lastSettings_.clear();
        lastStreamConfigCounter_ = config.streamConfigCounter;
        ++configGeneration_;
    }

    out->reserve(newPlan.streams.size());
    for (const StreamSpec& spec : newPlan.streams) {
        HalStream hal{};
        hal.id = spec.id;
        hal.overrideFormat = spec.overrideFormat;
        hal.overrideDataSpace = spec.dataSpace;
        hal.producerUsage = BufferUsage::CPU_WRITE_OFTEN;
        hal.consumerUsage = static_cast<BufferUsage>(0);
        hal.maxBuffers = spec.maxBuffers;
        hal.physicalCameraId.clear();
        hal.supportOffline = false;
        hal.enableHalBufferManager = false;
        out->push_back(std::move(hal));
    }
    return Status::OK;
}

ndk::ScopedAStatus CameraSession::configureStreams(
        const ::aidl::android::hardware::camera::device::StreamConfiguration& config,
        std::vector<HalStream>* out) {
    return FromStatus(configureStreamsInternal(config, out));
}

ndk::ScopedAStatus CameraSession::configureStreamsV2(
        const ::aidl::android::hardware::camera::device::StreamConfiguration& config,
        ::aidl::android::hardware::camera::device::ConfigureStreamsRet* out) {
    if (out == nullptr) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    std::vector<HalStream> streams;
    const Status status = configureStreamsInternal(config, &streams);
    if (status == Status::OK) {
        out->halStreams = std::move(streams);
    }
    return FromStatus(status);
}

ndk::ScopedAStatus CameraSession::constructDefaultRequestSettings(RequestTemplate type,
                                                                  CameraMetadata* out) {
    if (closed_.load()) {
        return FromStatus(Status::INTERNAL_ERROR);
    }
    if (out == nullptr || !characteristics_) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    Meta meta;
    std::string error;
    if (!characteristics_->buildDefaultRequest(type, &meta, &error)) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    return SerializeMetadata(meta, out) ? FromStatus(Status::OK)
                                        : FromStatus(Status::INTERNAL_ERROR);
}

ndk::ScopedAStatus CameraSession::getCaptureRequestMetadataQueue(
        MQDescriptor<int8_t, SynchronizedReadWrite>* out) {
    if (closed_.load()) {
        return FromStatus(Status::INTERNAL_ERROR);
    }
    if (out == nullptr) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    *out = requestQueue_.dupeDesc();
    return FromStatus(Status::OK);
}

ndk::ScopedAStatus CameraSession::getCaptureResultMetadataQueue(
        MQDescriptor<int8_t, SynchronizedReadWrite>* out) {
    if (closed_.load()) {
        return FromStatus(Status::INTERNAL_ERROR);
    }
    if (out == nullptr) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    *out = resultQueue_.dupeDesc();
    return FromStatus(Status::OK);
}

ndk::ScopedAStatus CameraSession::isReconfigurationRequired(const CameraMetadata& oldParams,
                                                            const CameraMetadata& newParams,
                                                            bool* required) {
    if (closed_.load()) {
        return FromStatus(Status::INTERNAL_ERROR);
    }
    if (required == nullptr) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    Meta oldMeta;
    Meta newMeta;
    bool oldEmpty = false;
    bool newEmpty = false;
    std::string error;
    if (!ParseMetadata(oldParams, &oldMeta, &oldEmpty, &error) ||
        !ParseMetadata(newParams, &newMeta, &newEmpty, &error)) {
        return FromStatus(Status::INTERNAL_ERROR);
    }
    if (oldEmpty && newEmpty) {
        *required = false;
        return FromStatus(Status::OK);
    }
    if (oldEmpty != newEmpty) {
        *required = true;
        return FromStatus(Status::OK);
    }
    oldMeta.sort();
    newMeta.sort();
    WireMeta oldWire;
    WireMeta newWire;
    if (!SerializeMetadata(oldMeta, &oldWire) || !SerializeMetadata(newMeta, &newWire)) {
        return FromStatus(Status::INTERNAL_ERROR);
    }
    *required = oldWire.metadata != newWire.metadata;
    return FromStatus(Status::OK);
}

ndk::ScopedAStatus CameraSession::processCaptureRequest(
        const std::vector<CaptureRequest>& requests,
        const std::vector<::aidl::android::hardware::camera::device::BufferCache>& cachesToRemove,
        int32_t* accepted) {
    if (accepted == nullptr) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    *accepted = 0;

    // Cache removals must be applied whether or not this call later fails.
    for (const ::aidl::android::hardware::camera::device::BufferCache& cache : cachesToRemove) {
        bufferCache_.removeBuffer(cache.streamId, cache.bufferId);
    }
    if (closed_.load()) {
        return FromStatus(Status::INTERNAL_ERROR);
    }
    if (requests.empty()) {
        return FromStatus(Status::OK);
    }

    std::lock_guard<std::mutex> requestLock(requestMutex_);
    std::lock_guard<std::mutex> stateLock(stateMutex_);
    if (closed_.load()) {
        return FromStatus(Status::INTERNAL_ERROR);
    }
    if (!configured_) {
        return FromStatus(Status::INTERNAL_ERROR);
    }

    const StreamPlan planSnapshot = plan_;
    int32_t count = 0;
    Status failure = Status::OK;

    for (const CaptureRequest& request : requests) {
        std::string error;
        Meta settings;
        if (request.fmqSettingsSize < 0) {
            failure = Status::ILLEGAL_ARGUMENT;
            break;
        }
        if (request.fmqSettingsSize > 0) {
            if (request.fmqSettingsSize > static_cast<int64_t>(kQueueSize) ||
                request.fmqSettingsSize > static_cast<int64_t>(kMaxMetadataBytes) ||
                !request.settings.metadata.empty()) {
                failure = Status::ILLEGAL_ARGUMENT;
                break;
            }
            WireMeta fmqMeta;
            fmqMeta.metadata.resize(static_cast<size_t>(request.fmqSettingsSize));
            if (!requestQueue_.read(reinterpret_cast<int8_t*>(fmqMeta.metadata.data()),
                                    static_cast<size_t>(request.fmqSettingsSize)) ||
                !ParseMetadata(fmqMeta, &settings, /*allowEmpty=*/false, &error)) {
                failure = Status::ILLEGAL_ARGUMENT;
                break;
            }
        } else if (request.settings.metadata.empty()) {
            if (firstRequest_ || !hasLastSettings_) {
                failure = Status::ILLEGAL_ARGUMENT;
                break;
            }
            settings = lastSettings_;
        } else if (!ParseMetadata(request.settings, &settings, /*allowEmpty=*/false, &error)) {
            failure = Status::ILLEGAL_ARGUMENT;
            break;
        }

        ControlInputs controls;
        if (!characteristics_->parseRequestSettings(settings, &controls, &error)) {
            ALOGV("pvhk4.camera: capture request settings rejected: %s", error.c_str());
            failure = Status::ILLEGAL_ARGUMENT;
            break;
        }
        if (request.inputBuffer.streamId != -1 || request.outputBuffers.empty()) {
            failure = Status::ILLEGAL_ARGUMENT;
            break;
        }

        std::shared_ptr<CaptureJob> job = std::make_shared<CaptureJob>();
        job->frameNumber = request.frameNumber;
        job->controls = controls;
        job->settings = settings;
        job->crop[0] = controls.cropLeft;
        job->crop[1] = controls.cropTop;
        job->crop[2] = controls.cropRight;
        job->crop[3] = controls.cropBottom;

        std::set<int32_t> seenStreams;
        std::vector<std::pair<int32_t, int64_t>> newlyCached;
        bool invalid = false;
        for (const StreamBuffer& buffer : request.outputBuffers) {
            if (buffer.status != BufferStatus::OK ||
                !seenStreams.insert(buffer.streamId).second) {
                invalid = true;
                break;
            }
            const StreamSpec* spec = planSnapshot.findStream(buffer.streamId);
            if (spec == nullptr) {
                invalid = true;
                break;
            }
            const bool wasCached = bufferCache_.contains(buffer.streamId, buffer.bufferId);
            JobOutput output;
            output.streamId = buffer.streamId;
            output.bufferId = buffer.bufferId;
            output.spec = *spec;
            output.color = planSnapshot.color;
            if (!bufferCache_.acquire(buffer.streamId, buffer.bufferId, buffer.buffer,
                                      &output.cached, &error)) {
                ALOGV("pvhk4.camera: buffer acquire failed: %s", error.c_str());
                invalid = true;
                break;
            }
            if (!wasCached) {
                newlyCached.emplace_back(buffer.streamId, buffer.bufferId);
            }
            if (!ImportFenceFd(buffer.acquireFence, &output.acquireFd, &error)) {
                ALOGV("pvhk4.camera: acquire fence rejected: %s", error.c_str());
                if (output.cached) {
                    output.cached->release();
                }
                invalid = true;
                break;
            }
            job->outputs.push_back(std::move(output));
        }
        if (invalid) {
            ReleaseJobOutputs(&job->outputs);
            for (const auto& [streamId, bufferId] : newlyCached) {
                bufferCache_.removeBuffer(streamId, bufferId);
            }
            failure = Status::ILLEGAL_ARGUMENT;
            break;
        }
        if (!worker_->submit(job)) {
            ReleaseJobOutputs(&job->outputs);
            for (const auto& [streamId, bufferId] : newlyCached) {
                bufferCache_.removeBuffer(streamId, bufferId);
            }
            failure = Status::INTERNAL_ERROR;
            break;
        }
        firstRequest_ = false;
        lastSettings_ = settings;
        hasLastSettings_ = true;
        ++count;
    }

    *accepted = count;
    return FromStatus(failure);
}

ndk::ScopedAStatus CameraSession::flush() {
    if (closed_.load()) {
        return FromStatus(Status::INTERNAL_ERROR);
    }
    std::lock_guard<std::mutex> interfaceLock(interfaceMutex_);
    if (closed_.load()) {
        return FromStatus(Status::INTERNAL_ERROR);
    }
    bool isConfigured = false;
    {
        std::lock_guard<std::mutex> stateLock(stateMutex_);
        isConfigured = configured_;
    }
    if (isConfigured && worker_ && !worker_->flush()) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        configured_ = false;
        return FromStatus(Status::INTERNAL_ERROR);
    }
    return FromStatus(Status::OK);
}

ndk::ScopedAStatus CameraSession::signalStreamFlush(const std::vector<int32_t>& streamIds,
                                                    int32_t streamConfigCounter) {
    (void)streamIds;
    if (closed_.load()) {
        return FromStatus(Status::INTERNAL_ERROR);
    }
    std::lock_guard<std::mutex> stateLock(stateMutex_);
    if (streamConfigCounter < lastStreamConfigCounter_) {
        return FromStatus(Status::OK);
    }
    // The request worker returns every accepted capture in FIFO order; nothing
    // needs to be forcibly aborted for a valid (non-stale) signal.
    return FromStatus(Status::OK);
}

ndk::ScopedAStatus CameraSession::switchToOffline(
        const std::vector<int32_t>& streamsToKeep,
        ::aidl::android::hardware::camera::device::CameraOfflineSessionInfo* offlineInfo,
        std::shared_ptr<::aidl::android::hardware::camera::device::ICameraOfflineSession>*
                sessionOut) {
    if (closed_.load()) {
        return FromStatus(Status::INTERNAL_ERROR);
    }
    if (offlineInfo == nullptr || sessionOut == nullptr) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    if (!streamsToKeep.empty()) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }

    std::lock_guard<std::mutex> interfaceLock(interfaceMutex_);
    std::lock_guard<std::mutex> requestLock(requestMutex_);
    if (closed_.load()) {
        return FromStatus(Status::INTERNAL_ERROR);
    }
    if (!worker_->flush()) {
        std::lock_guard<std::mutex> lock(stateMutex_);
        configured_ = false;
        return FromStatus(Status::INTERNAL_ERROR);
    }
    pipeline_->stop();
    {
        std::lock_guard<std::mutex> stateLock(stateMutex_);
        configured_ = false;
        plan_ = StreamPlan{};
        firstRequest_ = true;
        hasLastSettings_ = false;
        lastSettings_.clear();
        ++configGeneration_;
    }
    bufferCache_.freeAll();
    *offlineInfo = ::aidl::android::hardware::camera::device::CameraOfflineSessionInfo{};
    *sessionOut = nullptr;
    return FromStatus(Status::OK);
}

ndk::ScopedAStatus CameraSession::repeatingRequestEnd(int32_t frameNumber,
                                                      const std::vector<int32_t>& streamIds) {
    (void)streamIds;
    lastRepeatingEndFrame_.store(frameNumber);
    return FromStatus(Status::OK);
}

}  // namespace pvhk4
