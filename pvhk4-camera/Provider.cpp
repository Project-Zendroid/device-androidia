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

#include "Provider.h"

#include <chrono>
#include <log/log.h>

#include <aidl/android/hardware/camera/common/VendorTagSection.h>
#include <aidl/android/hardware/camera/device/ICameraDevice.h>

#include "CameraDevice.h"
#include "DeviceNames.h"
#include "MediaGraph.h"

namespace pvhk4 {
namespace {

ndk::ScopedAStatus FromStatus(Status status) {
    return status == Status::OK
                   ? ndk::ScopedAStatus::ok()
                   : ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(status));
}

int SensorIndex(const SensorProfile& profile) {
    return &profile == &kFrontSensor ? 1 : 0;
}

bool ProbeResultIsReady(std::atomic<bool>* ready, const SensorProfile& profile,
                        const char* label, bool logFailure) {
    std::string error;
    if (MediaGraph::probe(profile, &error)) {
        if (!ready->exchange(true)) {
            ALOGI("pvhk4.camera: media graph ready for %s (%s)", label, profile.entityPrefix);
        }
        return true;
    }
    ready->store(false);
    if (logFailure) {
        ALOGI("pvhk4.camera: waiting for %s media graph: %s", label, error.c_str());
    }
    return false;
}

}  // namespace

LeaseToken::~LeaseToken() {
    if (auto provider = this->provider.lock()) {
        provider->releaseLease(id);
    }
}

Provider::Provider() {
    characteristics_[0] = std::make_shared<Characteristics>(kRearSensor);
    characteristics_[1] = std::make_shared<Characteristics>(kFrontSensor);
    if (!characteristics_[0]->valid() || !characteristics_[1]->valid()) {
        ALOGE("pvhk4.camera: failed to build static camera characteristics");
    }
    monitorThread_ = std::thread(&Provider::monitorLoop, this);
}

Provider::~Provider() {
    {
        std::lock_guard<std::mutex> lock(monitorMutex_);
        monitorStop_ = true;
    }
    monitorCv_.notify_all();
    if (monitorThread_.joinable()) {
        monitorThread_.join();
    }
}

void Provider::monitorLoop() {
    bool loggedRear = false;
    bool loggedFront = false;
    while (true) {
        {
            std::unique_lock<std::mutex> lock(monitorMutex_);
            if (monitorCv_.wait_for(lock, std::chrono::milliseconds(200),
                                    [&] { return monitorStop_; })) {
                return;
            }
        }
        if (hasActiveLease()) {
            continue;
        }
        const bool rear = ProbeResultIsReady(&rearReady_, kRearSensor, "rear", !loggedRear);
        const bool front = ProbeResultIsReady(&frontReady_, kFrontSensor, "front", !loggedFront);
        if (!rear) {
            rearReady_.store(false);
            loggedRear = true;
        }
        if (!front) {
            frontReady_.store(false);
            loggedFront = true;
        }
        if (rear && front) {
            ALOGI("pvhk4.camera: both internal sensors are present");
            return;
        }
        std::unique_lock<std::mutex> lock(monitorMutex_);
        if (monitorCv_.wait_for(lock, std::chrono::seconds(2), [&] { return monitorStop_; })) {
            return;
        }
    }
}

bool Provider::hasActiveLease() const {
    std::lock_guard<std::mutex> lock(leaseMutex_);
    return activeLeaseId_ != 0;
}

ndk::ScopedAStatus Provider::setCallback(
        const std::shared_ptr<ICameraProviderCallback>& callback) {
    if (callback == nullptr) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    std::lock_guard<std::mutex> lock(callbackMutex_);
    callback_ = callback;
    return FromStatus(Status::OK);
}

ndk::ScopedAStatus Provider::getVendorTags(
        std::vector<::aidl::android::hardware::camera::common::VendorTagSection>* out) {
    if (out == nullptr) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    out->clear();
    return FromStatus(Status::OK);
}

ndk::ScopedAStatus Provider::getCameraIdList(std::vector<std::string>* out) {
    if (out == nullptr) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    // Internal camera IDs are stable even while a late-probing sensor is not
    // ready yet. open()/configureStreams() report the detailed availability.
    *out = {MakeDeviceName(kRearSensor), MakeDeviceName(kFrontSensor)};
    return FromStatus(Status::OK);
}

ndk::ScopedAStatus Provider::getCameraDeviceInterface(
        const std::string& cameraDeviceName,
        std::shared_ptr<::aidl::android::hardware::camera::device::ICameraDevice>* out) {
    if (out == nullptr) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    const SensorProfile* profile = nullptr;
    if (cameraDeviceName == MakeDeviceName(kRearSensor)) {
        profile = &kRearSensor;
    } else if (cameraDeviceName == MakeDeviceName(kFrontSensor)) {
        profile = &kFrontSensor;
    } else {
        out->reset();
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    const auto characteristics = characteristicsFor(*profile);
    if (!characteristics || !characteristics->valid()) {
        out->reset();
        return FromStatus(Status::INTERNAL_ERROR);
    }
    auto self = this->ref<Provider>();
    std::shared_ptr<CameraDevice> device =
            ndk::SharedRefBase::make<CameraDevice>(self, characteristics);
    if (!device) {
        out->reset();
        return FromStatus(Status::INTERNAL_ERROR);
    }
    *out = std::move(device);
    return FromStatus(Status::OK);
}

ndk::ScopedAStatus Provider::notifyDeviceStateChange(int64_t state) {
    {
        std::lock_guard<std::mutex> lock(callbackMutex_);
        deviceState_ = state;
    }
    return FromStatus(Status::OK);
}

ndk::ScopedAStatus Provider::getConcurrentCameraIds(
        std::vector<ConcurrentCameraIdCombination>* out) {
    if (out == nullptr) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    out->clear();
    return FromStatus(Status::OK);
}

ndk::ScopedAStatus Provider::isConcurrentStreamCombinationSupported(
        const std::vector<CameraIdAndStreamCombination>& configs, bool* supported) {
    (void)configs;
    if (supported == nullptr) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    *supported = false;
    return FromStatus(Status::OK);
}

Status Provider::acquireLease(const SensorProfile& profile,
                              std::shared_ptr<LeaseToken>* token) {
    if (token == nullptr) {
        return Status::ILLEGAL_ARGUMENT;
    }
    std::lock_guard<std::mutex> lock(leaseMutex_);
    if (activeLeaseId_ != 0) {
        return activeProfile_ == &profile ? Status::CAMERA_IN_USE
                                          : Status::MAX_CAMERAS_IN_USE;
    }
    auto lease = std::make_shared<LeaseToken>();
    lease->id = nextLeaseId_++;
    if (nextLeaseId_ == 0) {
        nextLeaseId_ = 1;
    }
    lease->profile = &profile;
    lease->provider = this->ref<Provider>();
    activeLeaseId_ = lease->id;
    activeProfile_ = &profile;
    *token = std::move(lease);
    return Status::OK;
}

void Provider::releaseLease(uint64_t id) {
    std::lock_guard<std::mutex> lock(leaseMutex_);
    if (id != 0 && activeLeaseId_ == id) {
        activeLeaseId_ = 0;
        activeProfile_ = nullptr;
    }
}

bool Provider::waitForDeviceReady(const SensorProfile& profile, int timeoutMs,
                                  std::string* error) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    std::string lastError = "device graph not probed";
    do {
        if (MediaGraph::probe(profile, &lastError)) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    } while (std::chrono::steady_clock::now() < deadline);
    if (error != nullptr) {
        *error = lastError;
    }
    return false;
}

std::shared_ptr<const Characteristics> Provider::characteristicsFor(
        const SensorProfile& profile) const {
    return characteristics_[SensorIndex(profile)];
}

}  // namespace pvhk4
