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
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <aidl/android/hardware/camera/common/Status.h>
#include <aidl/android/hardware/camera/device/BnCameraDeviceSession.h>
#include <aidl/android/hardware/camera/device/CameraMetadata.h>
#include <aidl/android/hardware/camera/device/StreamConfiguration.h>
#include <aidl/android/hardware/common/fmq/MQDescriptor.h>
#include <aidl/android/hardware/common/fmq/SynchronizedReadWrite.h>

#include <fmq/AidlMessageQueue.h>

#include "BufferCache.h"
#include "CameraPipeline.h"
#include "Characteristics.h"
#include "DirectPipeline.h"
#include "Provider.h"
#include "RequestWorker.h"
#include "StreamPlan.h"

namespace pvhk4 {

using ::aidl::android::hardware::camera::device::BnCameraDeviceSession;
using ::aidl::android::hardware::camera::device::CameraMetadata;
using ::aidl::android::hardware::camera::device::ICameraDeviceCallback;
using ::aidl::android::hardware::common::fmq::MQDescriptor;
using ::aidl::android::hardware::common::fmq::SynchronizedReadWrite;

class CameraSession final : public BnCameraDeviceSession {
  public:
    CameraSession(std::shared_ptr<Provider> provider,
                  std::shared_ptr<const Characteristics> characteristics,
                  std::shared_ptr<LeaseToken> lease,
                  std::shared_ptr<ICameraDeviceCallback> callback);
    ~CameraSession() override;

    ndk::ScopedAStatus close() override;
    ndk::ScopedAStatus configureStreams(
            const ::aidl::android::hardware::camera::device::StreamConfiguration& config,
            std::vector<::aidl::android::hardware::camera::device::HalStream>* out) override;
    ndk::ScopedAStatus constructDefaultRequestSettings(
            ::aidl::android::hardware::camera::device::RequestTemplate type,
            CameraMetadata* out) override;
    ndk::ScopedAStatus flush() override;
    ndk::ScopedAStatus getCaptureRequestMetadataQueue(
            MQDescriptor<int8_t, SynchronizedReadWrite>* out) override;
    ndk::ScopedAStatus getCaptureResultMetadataQueue(
            MQDescriptor<int8_t, SynchronizedReadWrite>* out) override;
    ndk::ScopedAStatus isReconfigurationRequired(const CameraMetadata& oldParams,
                                                 const CameraMetadata& newParams,
                                                 bool* required) override;
    ndk::ScopedAStatus processCaptureRequest(
            const std::vector<::aidl::android::hardware::camera::device::CaptureRequest>& requests,
            const std::vector<::aidl::android::hardware::camera::device::BufferCache>&
                    cachesToRemove,
            int32_t* accepted) override;
    ndk::ScopedAStatus signalStreamFlush(const std::vector<int32_t>& streamIds,
                                         int32_t streamConfigCounter) override;
    ndk::ScopedAStatus switchToOffline(
            const std::vector<int32_t>& streamsToKeep,
            ::aidl::android::hardware::camera::device::CameraOfflineSessionInfo* offlineInfo,
            std::shared_ptr<
                    ::aidl::android::hardware::camera::device::ICameraOfflineSession>* sessionOut)
            override;
    ndk::ScopedAStatus repeatingRequestEnd(int32_t frameNumber,
                                           const std::vector<int32_t>& streamIds) override;
    ndk::ScopedAStatus configureStreamsV2(
            const ::aidl::android::hardware::camera::device::StreamConfiguration& config,
            ::aidl::android::hardware::camera::device::ConfigureStreamsRet* out) override;

    bool isValid() const { return valid_; }
    bool isClosed() const { return closed_.load(); }

  private:
    using MetadataQueue =
            ::android::AidlMessageQueue<int8_t, SynchronizedReadWrite>;

    Status configureStreamsInternal(
            const ::aidl::android::hardware::camera::device::StreamConfiguration& config,
            std::vector<::aidl::android::hardware::camera::device::HalStream>* out);
    void closeInternal();

    std::shared_ptr<Provider> provider_;
    std::shared_ptr<const Characteristics> characteristics_;
    std::shared_ptr<LeaseToken> lease_;
    std::shared_ptr<ICameraDeviceCallback> callback_;
    std::unique_ptr<DirectPipeline> pipeline_;
    BufferCache bufferCache_;
    std::unique_ptr<RequestWorker> worker_;
    MetadataQueue requestQueue_;
    MetadataQueue resultQueue_;
    bool valid_ = false;

    std::mutex interfaceMutex_;
    std::mutex requestMutex_;
    std::mutex stateMutex_;
    std::atomic<bool> closed_{false};
    bool configured_ = false;
    StreamPlan plan_;
    bool firstRequest_ = true;
    bool hasLastSettings_ = false;
    Meta lastSettings_;
    int32_t lastStreamConfigCounter_ = 0;
    uint64_t configGeneration_ = 0;
    std::atomic<int64_t> lastRepeatingEndFrame_{-1};
};

}  // namespace pvhk4
