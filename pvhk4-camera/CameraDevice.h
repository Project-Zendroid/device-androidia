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

#include <memory>
#include <mutex>
#include <string>

#include <aidl/android/hardware/camera/common/CameraResourceCost.h>
#include <aidl/android/hardware/camera/device/BnCameraDevice.h>

#include "Characteristics.h"
#include "Provider.h"

namespace pvhk4 {

class CameraSession;

class CameraDevice final : public ::aidl::android::hardware::camera::device::BnCameraDevice {
  public:
    CameraDevice(std::weak_ptr<Provider> provider,
                 std::shared_ptr<const Characteristics> characteristics);
    ~CameraDevice() override;

    ndk::ScopedAStatus getCameraCharacteristics(
            ::aidl::android::hardware::camera::device::CameraMetadata* out) override;
    ndk::ScopedAStatus getPhysicalCameraCharacteristics(
            const std::string& physicalCameraId,
            ::aidl::android::hardware::camera::device::CameraMetadata* out) override;
    ndk::ScopedAStatus getResourceCost(
            ::aidl::android::hardware::camera::common::CameraResourceCost* out) override;
    ndk::ScopedAStatus isStreamCombinationSupported(
            const ::aidl::android::hardware::camera::device::StreamConfiguration& config,
            bool* supported) override;
    ndk::ScopedAStatus open(
            const std::shared_ptr<::aidl::android::hardware::camera::device::ICameraDeviceCallback>&
                    callback,
            std::shared_ptr<::aidl::android::hardware::camera::device::ICameraDeviceSession>*
                    sessionOut) override;
    ndk::ScopedAStatus openInjectionSession(
            const std::shared_ptr<::aidl::android::hardware::camera::device::ICameraDeviceCallback>&
                    callback,
            std::shared_ptr<::aidl::android::hardware::camera::device::ICameraInjectionSession>*
                    sessionOut) override;
    ndk::ScopedAStatus setTorchMode(bool on) override;
    ndk::ScopedAStatus turnOnTorchWithStrengthLevel(int32_t strength) override;
    ndk::ScopedAStatus getTorchStrengthLevel(int32_t* strength) override;
    ndk::ScopedAStatus constructDefaultRequestSettings(
            ::aidl::android::hardware::camera::device::RequestTemplate type,
            ::aidl::android::hardware::camera::device::CameraMetadata* out) override;
    ndk::ScopedAStatus isStreamCombinationWithSettingsSupported(
            const ::aidl::android::hardware::camera::device::StreamConfiguration& config,
            bool* supported) override;
    ndk::ScopedAStatus getSessionCharacteristics(
            const ::aidl::android::hardware::camera::device::StreamConfiguration& config,
            ::aidl::android::hardware::camera::device::CameraMetadata* out) override;

  private:
    std::weak_ptr<Provider> provider_;
    std::shared_ptr<const Characteristics> characteristics_;
    std::mutex sessionMutex_;
    std::weak_ptr<CameraSession> session_;
};

}  // namespace pvhk4
