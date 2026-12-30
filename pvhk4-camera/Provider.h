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
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <aidl/android/hardware/camera/common/Status.h>
#include <aidl/android/hardware/camera/common/VendorTagSection.h>
#include <aidl/android/hardware/camera/device/ICameraDevice.h>
#include <aidl/android/hardware/camera/provider/BnCameraProvider.h>

#include "Characteristics.h"
#include "SensorProfiles.h"

namespace pvhk4 {

using ::aidl::android::hardware::camera::common::Status;
using ::aidl::android::hardware::camera::provider::BnCameraProvider;
using ::aidl::android::hardware::camera::provider::CameraIdAndStreamCombination;
using ::aidl::android::hardware::camera::provider::ConcurrentCameraIdCombination;
using ::aidl::android::hardware::camera::provider::ICameraProviderCallback;

class Provider;

struct LeaseToken {
    std::weak_ptr<Provider> provider;
    uint64_t id = 0;
    const SensorProfile* profile = nullptr;

    ~LeaseToken();
};

class Provider final : public BnCameraProvider {
  public:
    Provider();
    ~Provider() override;

    ndk::ScopedAStatus setCallback(
            const std::shared_ptr<ICameraProviderCallback>& callback) override;
    ndk::ScopedAStatus getVendorTags(
            std::vector<::aidl::android::hardware::camera::common::VendorTagSection>* out) override;
    ndk::ScopedAStatus getCameraIdList(std::vector<std::string>* out) override;
    ndk::ScopedAStatus getCameraDeviceInterface(
            const std::string& cameraDeviceName,
            std::shared_ptr<::aidl::android::hardware::camera::device::ICameraDevice>* out) override;
    ndk::ScopedAStatus notifyDeviceStateChange(int64_t state) override;
    ndk::ScopedAStatus getConcurrentCameraIds(
            std::vector<ConcurrentCameraIdCombination>* out) override;
    ndk::ScopedAStatus isConcurrentStreamCombinationSupported(
            const std::vector<CameraIdAndStreamCombination>& configs, bool* supported) override;

    Status acquireLease(const SensorProfile& profile, std::shared_ptr<LeaseToken>* token);
    void releaseLease(uint64_t id);

    bool waitForDeviceReady(const SensorProfile& profile, int timeoutMs, std::string* error);
    std::shared_ptr<const Characteristics> characteristicsFor(const SensorProfile& profile) const;

  private:
    void monitorLoop();
    bool hasActiveLease() const;

    std::shared_ptr<const Characteristics> characteristics_[2];
    mutable std::mutex leaseMutex_;
    const SensorProfile* activeProfile_ = nullptr;
    uint64_t activeLeaseId_ = 0;
    uint64_t nextLeaseId_ = 1;

    std::mutex callbackMutex_;
    std::shared_ptr<ICameraProviderCallback> callback_;
    int64_t deviceState_ = 0;

    std::thread monitorThread_;
    mutable std::mutex monitorMutex_;
    std::condition_variable monitorCv_;
    bool monitorStop_ = false;
    std::atomic<bool> rearReady_{false};
    std::atomic<bool> frontReady_{false};
};

}  // namespace pvhk4
