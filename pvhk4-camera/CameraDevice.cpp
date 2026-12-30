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

#include "CameraDevice.h"

#include <log/log.h>

#include "CameraSession.h"
#include "DeviceNames.h"
#include "MetadataUtils.h"
#include "StreamPlan.h"

namespace pvhk4 {
namespace {

ndk::ScopedAStatus FromStatus(Status status) {
    return status == Status::OK
                   ? ndk::ScopedAStatus::ok()
                   : ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int32_t>(status));
}

}  // namespace

CameraDevice::CameraDevice(std::weak_ptr<Provider> provider,
                           std::shared_ptr<const Characteristics> characteristics)
    : provider_(std::move(provider)), characteristics_(std::move(characteristics)) {}

CameraDevice::~CameraDevice() = default;

ndk::ScopedAStatus CameraDevice::getCameraCharacteristics(
        ::aidl::android::hardware::camera::device::CameraMetadata* out) {
    if (out == nullptr) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    out->metadata.clear();
    if (!characteristics_ || !characteristics_->valid()) {
        return FromStatus(Status::INTERNAL_ERROR);
    }
    return characteristics_->serializeStatic(out) ? FromStatus(Status::OK)
                                                  : FromStatus(Status::INTERNAL_ERROR);
}

ndk::ScopedAStatus CameraDevice::getPhysicalCameraCharacteristics(
        const std::string& physicalCameraId,
        ::aidl::android::hardware::camera::device::CameraMetadata* out) {
    (void)physicalCameraId;
    if (out != nullptr) {
        out->metadata.clear();
    }
    return FromStatus(Status::ILLEGAL_ARGUMENT);
}

ndk::ScopedAStatus CameraDevice::getResourceCost(
        ::aidl::android::hardware::camera::common::CameraResourceCost* out) {
    if (out == nullptr || !characteristics_) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    out->resourceCost = 100;
    const bool isRear = characteristics_->profile().id == kRearSensor.id;
    out->conflictingDevices = {MakeDeviceName(isRear ? kFrontSensor : kRearSensor)};
    return FromStatus(Status::OK);
}

ndk::ScopedAStatus CameraDevice::isStreamCombinationSupported(
        const ::aidl::android::hardware::camera::device::StreamConfiguration& config,
        bool* supported) {
    if (supported == nullptr || !characteristics_) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    StreamPlan plan;
    std::string error;
    const Status status = StreamPlan::build(characteristics_->profile(), config,
                                            /*forConfigure=*/false,
                                            /*withSessionSettings=*/false, &plan, &error);
    *supported = status == Status::OK;
    if (status != Status::OK) {
        ALOGV("pvhk4.camera: stream combination %s unsupported: %s",
              characteristics_->profile().displayName, error.c_str());
    }
    return FromStatus(Status::OK);
}

ndk::ScopedAStatus CameraDevice::open(
        const std::shared_ptr<::aidl::android::hardware::camera::device::ICameraDeviceCallback>&
                callback,
        std::shared_ptr<::aidl::android::hardware::camera::device::ICameraDeviceSession>* sessionOut) {
    if (callback == nullptr || sessionOut == nullptr || !characteristics_) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    *sessionOut = nullptr;

    std::lock_guard<std::mutex> lock(sessionMutex_);
    if (auto existing = session_.lock(); existing && !existing->isClosed()) {
        return FromStatus(Status::CAMERA_IN_USE);
    }

    auto provider = provider_.lock();
    if (!provider) {
        return FromStatus(Status::INTERNAL_ERROR);
    }

    std::shared_ptr<LeaseToken> lease;
    const Status leaseStatus = provider->acquireLease(characteristics_->profile(), &lease);
    if (leaseStatus != Status::OK) {
        return FromStatus(leaseStatus);
    }

    std::string probeError;
    if (!provider->waitForDeviceReady(characteristics_->profile(), 1500, &probeError)) {
        ALOGE("pvhk4.camera: cannot open %s: %s", characteristics_->profile().displayName,
              probeError.c_str());
        return FromStatus(Status::CAMERA_DISCONNECTED);
    }

    auto session = ndk::SharedRefBase::make<CameraSession>(
            provider, characteristics_, lease, callback);
    if (!session || !session->isValid()) {
        ALOGE("pvhk4.camera: failed to allocate/start camera session");
        return FromStatus(Status::INTERNAL_ERROR);
    }
    session_ = session;
    *sessionOut = std::move(session);
    return FromStatus(Status::OK);
}

ndk::ScopedAStatus CameraDevice::openInjectionSession(
        const std::shared_ptr<::aidl::android::hardware::camera::device::ICameraDeviceCallback>&
                callback,
        std::shared_ptr<::aidl::android::hardware::camera::device::ICameraInjectionSession>*
                sessionOut) {
    (void)callback;
    (void)sessionOut;
    return FromStatus(Status::OPERATION_NOT_SUPPORTED);
}

ndk::ScopedAStatus CameraDevice::setTorchMode(bool on) {
    (void)on;
    return FromStatus(Status::OPERATION_NOT_SUPPORTED);
}

ndk::ScopedAStatus CameraDevice::turnOnTorchWithStrengthLevel(int32_t strength) {
    (void)strength;
    return FromStatus(Status::OPERATION_NOT_SUPPORTED);
}

ndk::ScopedAStatus CameraDevice::getTorchStrengthLevel(int32_t* strength) {
    (void)strength;
    return FromStatus(Status::OPERATION_NOT_SUPPORTED);
}

ndk::ScopedAStatus CameraDevice::constructDefaultRequestSettings(
        ::aidl::android::hardware::camera::device::RequestTemplate type,
        ::aidl::android::hardware::camera::device::CameraMetadata* out) {
    if (out == nullptr) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    out->metadata.clear();
    if (!characteristics_) {
        return FromStatus(Status::INTERNAL_ERROR);
    }
    Meta meta;
    std::string error;
    if (!characteristics_->buildDefaultRequest(type, &meta, &error)) {
        ALOGV("pvhk4.camera: constructDefaultRequestSettings(%d): %s",
              static_cast<int>(type), error.c_str());
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    return SerializeMetadata(meta, out) ? FromStatus(Status::OK)
                                        : FromStatus(Status::INTERNAL_ERROR);
}

ndk::ScopedAStatus CameraDevice::isStreamCombinationWithSettingsSupported(
        const ::aidl::android::hardware::camera::device::StreamConfiguration& config,
        bool* supported) {
    if (supported == nullptr || !characteristics_) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    StreamPlan plan;
    std::string error;
    const Status status = StreamPlan::build(characteristics_->profile(), config,
                                            /*forConfigure=*/false,
                                            /*withSessionSettings=*/true, &plan, &error);
    *supported = status == Status::OK;
    if (status != Status::OK) {
        ALOGV("pvhk4.camera: stream combination with settings unsupported: %s", error.c_str());
    }
    return FromStatus(Status::OK);
}

ndk::ScopedAStatus CameraDevice::getSessionCharacteristics(
        const ::aidl::android::hardware::camera::device::StreamConfiguration& config,
        ::aidl::android::hardware::camera::device::CameraMetadata* out) {
    if (out == nullptr) {
        return FromStatus(Status::ILLEGAL_ARGUMENT);
    }
    out->metadata.clear();
    if (!characteristics_) {
        return FromStatus(Status::INTERNAL_ERROR);
    }
    std::string error;
    const Status status = characteristics_->getSessionCharacteristics(config, out, &error);
    if (status != Status::OK) {
        ALOGV("pvhk4.camera: getSessionCharacteristics: %s", error.c_str());
    }
    return FromStatus(status);
}

}  // namespace pvhk4
