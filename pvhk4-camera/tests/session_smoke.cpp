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

// In-process Provider/CameraDevice/CameraSession smoke test. It drives the
// same AIDL classes as cameraserver, using real GraphicBuffer allocations, so
// C0/C1/C2 request, buffer-cache, flush, lifecycle and exclusivity paths can be
// exercised without installing the VINTF service.

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <fmq/AidlMessageQueue.h>
#include <sync/sync.h>
#include <ui/GraphicBufferAllocator.h>
#include <ui/Rect.h>

#include <aidl/android/hardware/camera/common/Status.h>
#include <aidl/android/hardware/camera/device/BnCameraDeviceCallback.h>
#include <aidl/android/hardware/camera/device/BufferCache.h>
#include <aidl/android/hardware/camera/device/BufferRequest.h>
#include <aidl/android/hardware/camera/device/BufferRequestStatus.h>
#include <aidl/android/hardware/camera/device/BufferStatus.h>
#include <aidl/android/hardware/camera/device/CameraBlob.h>
#include <aidl/android/hardware/camera/device/CameraMetadata.h>
#include <aidl/android/hardware/camera/device/CaptureRequest.h>
#include <aidl/android/hardware/camera/device/CaptureResult.h>
#include <aidl/android/hardware/camera/device/ErrorCode.h>
#include <aidl/android/hardware/camera/device/ErrorMsg.h>
#include <aidl/android/hardware/camera/device/HalStream.h>
#include <aidl/android/hardware/camera/device/ICameraDevice.h>
#include <aidl/android/hardware/camera/device/ICameraDeviceSession.h>
#include <aidl/android/hardware/camera/device/NotifyMsg.h>
#include <aidl/android/hardware/camera/device/RequestTemplate.h>
#include <aidl/android/hardware/camera/device/ShutterMsg.h>
#include <aidl/android/hardware/camera/device/Stream.h>
#include <aidl/android/hardware/camera/device/StreamBuffer.h>
#include <aidl/android/hardware/camera/device/StreamBufferRet.h>
#include <aidl/android/hardware/camera/device/StreamConfiguration.h>
#include <aidl/android/hardware/camera/device/StreamConfigurationMode.h>
#include <aidl/android/hardware/camera/device/StreamRotation.h>
#include <aidl/android/hardware/camera/device/StreamType.h>
#include <aidl/android/hardware/graphics/common/BufferUsage.h>
#include <aidl/android/hardware/graphics/common/Dataspace.h>
#include <aidl/android/hardware/graphics/common/PixelFormat.h>
#include <aidlcommonsupport/NativeHandle.h>
#include <HandleImporter.h>
#include <system/camera_metadata.h>

#include "MetadataUtils.h"
#include "Provider.h"

namespace pvhk4 {
namespace {

using ::aidl::android::hardware::camera::common::Status;
using ::aidl::android::hardware::camera::device::BnCameraDeviceCallback;
using ::aidl::android::hardware::camera::device::BufferCache;
using ::aidl::android::hardware::camera::device::BufferRequest;
using ::aidl::android::hardware::camera::device::BufferRequestStatus;
using ::aidl::android::hardware::camera::device::BufferStatus;
using ::aidl::android::hardware::camera::device::CameraBlob;
using ::aidl::android::hardware::camera::device::CameraMetadata;
using ::aidl::android::hardware::camera::device::CameraOfflineSessionInfo;
using ::aidl::android::hardware::camera::device::CaptureRequest;
using ::aidl::android::hardware::camera::device::CaptureResult;
using ::aidl::android::hardware::camera::device::ConfigureStreamsRet;
using ::aidl::android::hardware::camera::device::ErrorCode;
using ::aidl::android::hardware::camera::device::ErrorMsg;
using ::aidl::android::hardware::camera::device::HalStream;
using ::aidl::android::hardware::camera::device::ICameraDevice;
using ::aidl::android::hardware::camera::device::ICameraDeviceCallback;
using ::aidl::android::hardware::camera::device::ICameraDeviceSession;
using ::aidl::android::hardware::camera::device::NotifyMsg;
using ::aidl::android::hardware::camera::device::RequestTemplate;
using ::aidl::android::hardware::camera::device::ShutterMsg;
using ::aidl::android::hardware::camera::device::Stream;
using ::aidl::android::hardware::camera::device::StreamBuffer;
using ::aidl::android::hardware::common::fmq::MQDescriptor;
using ::aidl::android::hardware::common::fmq::SynchronizedReadWrite;
using ::aidl::android::hardware::camera::device::StreamBufferRet;
using ::aidl::android::hardware::camera::device::StreamConfiguration;
using ::aidl::android::hardware::camera::device::StreamConfigurationMode;
using ::aidl::android::hardware::camera::device::StreamRotation;
using ::aidl::android::hardware::camera::device::StreamType;
using ::aidl::android::hardware::graphics::common::BufferUsage;
using ::aidl::android::hardware::graphics::common::Dataspace;
using ::aidl::android::hardware::graphics::common::PixelFormat;

using ::android::GraphicBufferAllocator;
using ::android::hardware::camera::common::helper::HandleImporter;

#define CHECK_TRUE(cond, ...)                                  \
    do {                                                       \
        if (!(cond)) {                                         \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);        \
            printf(__VA_ARGS__);                               \
            printf("\n");                                      \
            return false;                                      \
        }                                                      \
    } while (0)

bool CloseFence(int fd) {
    if (fd >= 0) {
        ::close(fd);
    }
    return true;
}

struct StoredBuffer {
    int32_t streamId = -1;
    int64_t bufferId = 0;
    BufferStatus status = BufferStatus::ERROR;
    int releaseFence = -1;
};

struct StoredResult {
    int32_t frameNumber = 0;
    int32_t partialResult = 0;
    CameraMetadata result;
    std::vector<StoredBuffer> outputBuffers;
};

class TestCallback final : public BnCameraDeviceCallback {
  public:
    ndk::ScopedAStatus notify(const std::vector<NotifyMsg>& msgs) override {
        std::lock_guard<std::mutex> lock(mu_);
        for (const NotifyMsg& msg : msgs) {
            switch (msg.getTag()) {
                case NotifyMsg::Tag::shutter:
                    shutters_[msg.get<NotifyMsg::Tag::shutter>().frameNumber] =
                            msg.get<NotifyMsg::Tag::shutter>().timestamp;
                    break;
                case NotifyMsg::Tag::error: {
                    const ErrorMsg& err = msg.get<NotifyMsg::Tag::error>();
                    errors_[err.frameNumber].push_back(err);
                    break;
                }
                default:
                    break;
            }
        }
        cv_.notify_all();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus processCaptureResult(const std::vector<CaptureResult>& results) override {
        {
            std::lock_guard<std::mutex> lock(mu_);
            for (const CaptureResult& result : results) {
                StoredResult stored;
                stored.frameNumber = result.frameNumber;
                stored.partialResult = result.partialResult;
                stored.result = result.result;
                for (const StreamBuffer& buffer : result.outputBuffers) {
                    StoredBuffer out;
                    out.streamId = buffer.streamId;
                    out.bufferId = buffer.bufferId;
                    out.status = buffer.status;
                    if (!buffer.releaseFence.fds.empty() &&
                        buffer.releaseFence.fds[0].get() >= 0) {
                        out.releaseFence = ::dup(buffer.releaseFence.fds[0].get());
                    }
                    stored.outputBuffers.push_back(out);
                }
                results_[result.frameNumber].push_back(std::move(stored));
            }
        }
        cv_.notify_all();
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus requestStreamBuffers(
            const std::vector<BufferRequest>&,
            std::vector<StreamBufferRet>*,
            BufferRequestStatus* status) override {
        if (status != nullptr) {
            *status = BufferRequestStatus::FAILED_UNKNOWN;
        }
        return ndk::ScopedAStatus::ok();
    }

    ndk::ScopedAStatus returnStreamBuffers(const std::vector<StreamBuffer>&) override {
        return ndk::ScopedAStatus::ok();
    }

    bool WaitForResult(int32_t frameNumber, int timeoutMs, StoredResult* out) {
        std::unique_lock<std::mutex> lock(mu_);
        if (!cv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] {
                auto it = results_.find(frameNumber);
                return it != results_.end() && !it->second.empty();
            })) {
            return false;
        }
        *out = results_[frameNumber].front();
        return true;
    }

    bool WaitForShutter(int32_t frameNumber, int timeoutMs, int64_t* timestamp) {
        std::unique_lock<std::mutex> lock(mu_);
        if (!cv_.wait_for(lock, std::chrono::milliseconds(timeoutMs), [&] {
                return shutters_.find(frameNumber) != shutters_.end();
            })) {
            return false;
        }
        *timestamp = shutters_[frameNumber];
        return true;
    }

    bool HasError(int32_t frameNumber, ErrorCode code) {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = errors_.find(frameNumber);
        if (it == errors_.end()) {
            return false;
        }
        for (const ErrorMsg& err : it->second) {
            if (err.errorCode == code) {
                return true;
            }
        }
        return false;
    }

    void Clear() {
        std::lock_guard<std::mutex> lock(mu_);
        shutters_.clear();
        errors_.clear();
        results_.clear();
    }

  private:
    std::mutex mu_;
    std::condition_variable cv_;
    std::map<int32_t, int64_t> shutters_;
    std::map<int32_t, std::vector<ErrorMsg>> errors_;
    std::map<int32_t, std::vector<StoredResult>> results_;
};

struct TestBuffer {
    buffer_handle_t handle = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    int64_t bufferId = 0;
    PixelFormat format = PixelFormat::UNSPECIFIED;
    uint64_t usage = 0;
    int32_t bufferSize = 0;
};

bool AllocateBuffer(uint32_t width, uint32_t height, PixelFormat format, uint64_t usage,
                    int64_t bufferId, int32_t bufferSize, TestBuffer* out) {
    uint32_t stride = 0;
    const android::status_t status = GraphicBufferAllocator::get().allocateRawHandle(
            width, height, static_cast<int32_t>(format), 1, usage, &out->handle, &stride,
            "pvhk4-session-smoke");
    if (status != android::NO_ERROR || out->handle == nullptr) {
        printf("FAIL allocate format=0x%x %ux%u usage=0x%llx status=%d\n",
               static_cast<int>(format), width, height, static_cast<unsigned long long>(usage),
               status);
        return false;
    }
    out->width = width;
    out->height = height;
    out->bufferId = bufferId;
    out->format = format;
    out->usage = usage;
    out->bufferSize = bufferSize;
    return true;
}

void FreeBuffer(TestBuffer* buffer) {
    if (buffer != nullptr && buffer->handle != nullptr) {
        GraphicBufferAllocator::get().free(buffer->handle);
        buffer->handle = nullptr;
    }
}

bool WaitReleaseFence(int fenceFd) {
    if (fenceFd < 0) {
        return true;
    }
    const bool ok = sync_wait(fenceFd, 1000) == 0;
    ::close(fenceFd);
    return ok;
}

bool InspectYuv(const TestBuffer& buffer, uint32_t width, uint32_t height) {
    HandleImporter importer;
    android::Rect rect{0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height)};
    buffer_handle_t handle = buffer.handle;
    if (!importer.importBuffer(handle) || handle == nullptr) {
        printf("FAIL import YUV handle\n");
        return false;
    }
    android_ycbcr layout = importer.lockYCbCr(handle, buffer.usage, rect);
    if (layout.y == nullptr || layout.cb == nullptr || layout.cr == nullptr) {
        printf("FAIL lockYCbCr layout null\n");
        importer.freeBuffer(handle);
        return false;
    }
    uint64_t sumY = 0;
    uint64_t nonZero = 0;
    for (uint32_t y = 0; y < height; ++y) {
        const uint8_t* row = static_cast<const uint8_t*>(layout.y) +
                             static_cast<size_t>(y) * layout.ystride;
        for (uint32_t x = 0; x < width; ++x) {
            sumY += row[x];
            if (row[x] != 0) {
                ++nonZero;
            }
        }
    }
    CloseFence(importer.unlock(handle));
    importer.freeBuffer(handle);
    if (nonZero == 0) {
        printf("FAIL YUV buffer is all zero mean=%f\n", double(sumY) / (width * height));
        return false;
    }
    printf("YUV %ux%u ystride=%zu cstride=%zu step=%zu meanY=%.1f\n", width, height, layout.ystride,
           layout.cstride, layout.chroma_step, double(sumY) / (width * height));
    return true;
}

bool InspectJpeg(const TestBuffer& buffer, int32_t capacity) {
    HandleImporter importer;
    buffer_handle_t handle = buffer.handle;
    if (!importer.importBuffer(handle) || handle == nullptr) {
        printf("FAIL import JPEG handle\n");
        return false;
    }
    const uint64_t usage = buffer.usage | static_cast<uint64_t>(BufferUsage::CPU_READ_OFTEN);
    auto* base = static_cast<uint8_t*>(importer.lock(handle, usage, static_cast<size_t>(capacity)));
    if (base == nullptr) {
        printf("FAIL lock JPEG buffer\n");
        importer.freeBuffer(handle);
        return false;
    }
    const bool soI = base[0] == 0xFF && base[1] == 0xD8;
    CameraBlob footer{};
    memcpy(&footer, base + capacity - sizeof(CameraBlob), sizeof(CameraBlob));
    const bool ok = soI && footer.blobId == aidl::android::hardware::camera::device::CameraBlobId::JPEG &&
                    footer.blobSizeBytes > 0 &&
                    footer.blobSizeBytes <= capacity - static_cast<int32_t>(sizeof(CameraBlob));
    printf("JPEG blob=%d bytes=%d soi=%d\n", ok, footer.blobSizeBytes, soI);
    CloseFence(importer.unlock(handle));
    importer.freeBuffer(handle);
    return ok;
}

CaptureRequest MakeRequest(int32_t frameNumber, int32_t streamId, int64_t bufferId,
                           const CameraMetadata& settings, const TestBuffer& buffer,
                           bool sendHandle, bool emptySettings) {
    CaptureRequest request{};
    request.frameNumber = frameNumber;
    request.fmqSettingsSize = 0;
    if (!emptySettings) {
        request.settings = settings;
    }
    request.inputBuffer.streamId = -1;
    request.inputBuffer.bufferId = 0;
    StreamBuffer out{};
    out.streamId = streamId;
    out.bufferId = bufferId;
    if (sendHandle) {
        out.buffer = ::android::dupToAidl(buffer.handle);
    }
    out.status = BufferStatus::OK;
    request.outputBuffers.clear();
    request.outputBuffers.push_back(std::move(out));
    return request;
}

bool WaitAndCheckResult(TestCallback* callback, int32_t frameNumber, StoredResult* out) {
    CHECK_TRUE(callback->WaitForResult(frameNumber, 5000, out), "timeout waiting result frame %d",
               frameNumber);
    CHECK_TRUE(out->outputBuffers.size() == 1, "frame %d output buffer count %zu", frameNumber,
               out->outputBuffers.size());
    CHECK_TRUE(out->outputBuffers[0].status == BufferStatus::OK, "frame %d buffer error", frameNumber);
    CHECK_TRUE(WaitReleaseFence(out->outputBuffers[0].releaseFence),
               "frame %d release fence failed", frameNumber);
    CHECK_TRUE(!out->result.metadata.empty(), "frame %d empty metadata", frameNumber);
    int64_t shutterTs = 0;
    CHECK_TRUE(callback->WaitForShutter(frameNumber, 1000, &shutterTs),
               "frame %d missing shutter", frameNumber);
    Meta meta;
    std::string error;
    CHECK_TRUE(ParseMetadata(out->result, &meta, false, &error),
               "frame %d invalid metadata: %s", frameNumber, error.c_str());
    const auto ts = meta.find(ANDROID_SENSOR_TIMESTAMP);
    const auto ae = meta.find(ANDROID_CONTROL_AE_STATE);
    const auto exp = meta.find(ANDROID_SENSOR_EXPOSURE_TIME);
    const auto iso = meta.find(ANDROID_SENSOR_SENSITIVITY);
    const auto zoom = meta.find(ANDROID_CONTROL_ZOOM_RATIO);
    const auto fps = meta.find(ANDROID_CONTROL_AE_TARGET_FPS_RANGE);
    const auto transform = meta.find(ANDROID_COLOR_CORRECTION_TRANSFORM);
    const auto trigger = meta.find(ANDROID_CONTROL_AE_PRECAPTURE_TRIGGER);
    const auto afTrigger = meta.find(ANDROID_CONTROL_AF_TRIGGER);
    CHECK_TRUE(ts.count == 1 && ts.data.i64[0] == shutterTs,
               "frame %d timestamp mismatch %lld/%lld", frameNumber,
               static_cast<long long>(ts.count ? ts.data.i64[0] : 0),
               static_cast<long long>(shutterTs));
    CHECK_TRUE(ae.count == 1 && exp.count == 1 && iso.count == 1,
               "frame %d missing result controls", frameNumber);
    CHECK_TRUE(zoom.count == 1 && zoom.data.f[0] == 1.0f,
               "frame %d invalid zoom ratio", frameNumber);
    CHECK_TRUE(fps.count == 2 && fps.data.i32[0] == 15 && fps.data.i32[1] == 30,
               "frame %d invalid result FPS range", frameNumber);
    CHECK_TRUE(transform.type == TYPE_RATIONAL && transform.count == 9,
               "frame %d missing color transform", frameNumber);
    CHECK_TRUE(trigger.count == 1 && afTrigger.count == 1,
               "frame %d missing trigger result", frameNumber);
    return true;
}

ndk::ScopedAStatus SubmitOne(const std::shared_ptr<ICameraDeviceSession>& session,
                             CaptureRequest request, int32_t* accepted) {
    std::vector<CaptureRequest> requests;
    requests.push_back(std::move(request));
    return session->processCaptureRequest(requests, {}, accepted);
}

bool BuildStreamConfig(uint32_t width, uint32_t height, PixelFormat format,
                       Dataspace dataSpace, BufferUsage usage, int32_t bufferSize,
                       Stream* streamOut, StreamConfiguration* configOut) {
    Stream stream{};
    stream.id = 0;
    stream.streamType = StreamType::OUTPUT;
    stream.width = static_cast<int32_t>(width);
    stream.height = static_cast<int32_t>(height);
    stream.format = format;
    stream.dataSpace = dataSpace;
    stream.usage = usage;
    stream.rotation = StreamRotation::ROTATION_0;
    stream.groupId = -1;
    stream.bufferSize = bufferSize;
    configOut->streams = {stream};
    configOut->operationMode = StreamConfigurationMode::NORMAL_MODE;
    configOut->multiResolutionInputImage = false;
    configOut->streamConfigCounter = 1;
    *streamOut = stream;
    return true;
}

int Run() {
    auto provider = ndk::SharedRefBase::make<pvhk4::Provider>();
    if (!provider) {
        printf("FAIL provider allocation\n");
        return 1;
    }
    std::vector<std::string> ids;
    ndk::ScopedAStatus status = provider->getCameraIdList(&ids);
    CHECK_TRUE(status.isOk() && ids.size() == 2, "camera id list failed");
    printf("IDs: %s %s\n", ids[0].c_str(), ids[1].c_str());
    CHECK_TRUE(ids[0].find("/internal/0") != std::string::npos &&
                       ids[1].find("/internal/1") != std::string::npos,
               "unexpected camera ids");

    std::shared_ptr<ICameraDevice> rear;
    std::shared_ptr<ICameraDevice> front;
    CHECK_TRUE(provider->getCameraDeviceInterface(ids[0], &rear).isOk() && rear,
               "get rear interface failed");
    CHECK_TRUE(provider->getCameraDeviceInterface(ids[1], &front).isOk() && front,
               "get front interface failed");
    std::shared_ptr<ICameraDevice> unknown;
    CHECK_TRUE(provider->getCameraDeviceInterface("device@1.3/internal/99", &unknown)
                       .getServiceSpecificError() == static_cast<int32_t>(Status::ILLEGAL_ARGUMENT),
               "unknown camera id should fail with ILLEGAL_ARGUMENT");

    for (const auto& device : {rear, front}) {
        CameraMetadata chars;
        CHECK_TRUE(device->getCameraCharacteristics(&chars).isOk() && !chars.metadata.empty(),
                   "get characteristics failed");
        CameraMetadata phys;
        CHECK_TRUE(device->getPhysicalCameraCharacteristics("0", &phys)
                           .getServiceSpecificError() ==
                           static_cast<int32_t>(Status::ILLEGAL_ARGUMENT) &&
                           phys.metadata.empty(),
                   "physical characteristics handling failed");
        for (const RequestTemplate tpl :
             {RequestTemplate::PREVIEW, RequestTemplate::STILL_CAPTURE,
              RequestTemplate::VIDEO_RECORD, RequestTemplate::VIDEO_SNAPSHOT}) {
            CameraMetadata settings;
            CHECK_TRUE(device->constructDefaultRequestSettings(tpl, &settings).isOk() &&
                               !settings.metadata.empty(),
                       "default request template failed");
        }
        CameraMetadata manual;
        CHECK_TRUE(device->constructDefaultRequestSettings(RequestTemplate::MANUAL, &manual)
                           .getServiceSpecificError() ==
                           static_cast<int32_t>(Status::ILLEGAL_ARGUMENT),
                   "manual template should be rejected");
    }

    auto callback = ndk::SharedRefBase::make<TestCallback>();
    CHECK_TRUE(callback != nullptr, "callback allocation failed");
    std::shared_ptr<ICameraDeviceSession> session;
    CHECK_TRUE(rear->open(callback, &session).isOk() && session, "open rear failed");
    std::shared_ptr<ICameraDeviceSession> second;
    CHECK_TRUE(rear->open(callback, &second)
                       .getServiceSpecificError() ==
                       static_cast<int32_t>(Status::CAMERA_IN_USE),
               "second rear open should return CAMERA_IN_USE");
    CHECK_TRUE(front->open(callback, &second)
                       .getServiceSpecificError() ==
                       static_cast<int32_t>(Status::MAX_CAMERAS_IN_USE),
               "front open while rear open should return MAX_CAMERAS_IN_USE");

    // Configure YUV preview.
    Stream yuvStream;
    StreamConfiguration config;
    BuildStreamConfig(640, 480, PixelFormat::YCBCR_420_888, Dataspace::UNKNOWN,
                      static_cast<BufferUsage>(static_cast<uint64_t>(BufferUsage::CPU_READ_OFTEN) |
                                               static_cast<uint64_t>(BufferUsage::COMPOSER_OVERLAY)),
                      0, &yuvStream, &config);
    CameraMetadata previewSettings;
    CHECK_TRUE(session->constructDefaultRequestSettings(RequestTemplate::PREVIEW, &previewSettings)
                       .isOk(),
               "session preview template failed");
    config.sessionParams = previewSettings;
    std::vector<HalStream> halStreams;
    CHECK_TRUE(session->configureStreams(config, &halStreams).isOk() && halStreams.size() == 1,
               "configure YUV failed");
    const HalStream& hal = halStreams[0];
    CHECK_TRUE(hal.overrideFormat == PixelFormat::YCBCR_420_888 && hal.maxBuffers >= 3,
               "unexpected HalStream override/maxBuffers");
    printf("YUV HalStream fmt=0x%x producer=0x%llx maxBuffers=%d\n",
           static_cast<int>(hal.overrideFormat),
           static_cast<unsigned long long>(hal.producerUsage), hal.maxBuffers);

    const uint64_t yuvUsage = static_cast<uint64_t>(hal.producerUsage) |
                              static_cast<uint64_t>(BufferUsage::CPU_READ_OFTEN) |
                              static_cast<uint64_t>(BufferUsage::COMPOSER_OVERLAY);
    TestBuffer yuvBuffers[3];
    for (int i = 0; i < 3; ++i) {
        CHECK_TRUE(AllocateBuffer(640, 480, hal.overrideFormat, yuvUsage, i + 1, 0,
                                  &yuvBuffers[i]),
                   "allocate YUV buffer %d", i);
    }

    // Reject malformed requests without returning buffers.
    {
        std::vector<CaptureRequest> bad(1);
        bad[0] = MakeRequest(900, 99, 1, previewSettings, yuvBuffers[0], true, false);
        int32_t accepted = -1;
        CHECK_TRUE(session->processCaptureRequest(bad, {}, &accepted).getServiceSpecificError() ==
                           static_cast<int32_t>(Status::ILLEGAL_ARGUMENT) &&
                           accepted == 0,
                   "unknown stream should be rejected");
        bad[0] = MakeRequest(901, 0, 1, previewSettings, yuvBuffers[0], true, false);
        bad[0].outputBuffers.clear();
        CHECK_TRUE(session->processCaptureRequest(bad, {}, &accepted).getServiceSpecificError() ==
                           static_cast<int32_t>(Status::ILLEGAL_ARGUMENT) &&
                           accepted == 0,
                   "empty output should be rejected");
    }

    // Deliver the initial settings through FMQ and reuse them for the
    // remaining requests in the same call.
    {
        MQDescriptor<int8_t, SynchronizedReadWrite> descriptor;
        CHECK_TRUE(session->getCaptureRequestMetadataQueue(&descriptor).isOk(), "request FMQ");
        ::android::AidlMessageQueue<int8_t, SynchronizedReadWrite> queue(descriptor, false);
        const auto* settingsBytes = reinterpret_cast<const int8_t*>(previewSettings.metadata.data());
        CHECK_TRUE(queue.isValid() && queue.write(settingsBytes, previewSettings.metadata.size()),
                   "write request settings to FMQ");
        std::vector<CaptureRequest> requests;
        for (int i = 0; i < 3; ++i) {
            requests.push_back(MakeRequest(100 + i, 0, yuvBuffers[i].bufferId, previewSettings,
                                           yuvBuffers[i], true, true));
        }
        requests.front().fmqSettingsSize = static_cast<int64_t>(previewSettings.metadata.size());
        int32_t accepted = 0;
        CHECK_TRUE(session->processCaptureRequest(requests, {}, &accepted).isOk() && accepted == 3,
                   "burst submit failed accepted=%d", accepted);
        for (int i = 0; i < 3; ++i) {
            StoredResult result;
            CHECK_TRUE(WaitAndCheckResult(callback.get(), 100 + i, &result), "burst frame %d", i);
        }
        CHECK_TRUE(InspectYuv(yuvBuffers[0], 640, 480), "inspect YUV buffer failed");
    }

    // Empty settings and cached buffer handle (BufferCache lookup by ID).
    {
        CaptureRequest request = MakeRequest(110, 0, yuvBuffers[0].bufferId, previewSettings,
                                             yuvBuffers[0], false, true);
        int32_t accepted = 0;
        CHECK_TRUE(SubmitOne(session, std::move(request), &accepted).isOk() && accepted == 1,
                   "cached buffer request failed");
        StoredResult result;
        CHECK_TRUE(WaitAndCheckResult(callback.get(), 110, &result), "cached buffer frame");
        std::vector<BufferCache> remove = {{0, yuvBuffers[0].bufferId}};
        CHECK_TRUE(session->processCaptureRequest({}, remove, &accepted).isOk(), "cache removal");
        // After removal a new request with the handle must re-import successfully.
        request = MakeRequest(111, 0, yuvBuffers[0].bufferId, previewSettings, yuvBuffers[0],
                              true, false);
        CHECK_TRUE(SubmitOne(session, std::move(request), &accepted).isOk() && accepted == 1,
                   "re-import after cache removal failed");
        CHECK_TRUE(WaitAndCheckResult(callback.get(), 111, &result), "re-import frame");
    }

    // Flush drains every accepted request and leaves the session usable.
    {
        std::vector<CaptureRequest> requests;
        for (int i = 0; i < 3; ++i) {
            requests.push_back(MakeRequest(120 + i, 0, yuvBuffers[i].bufferId, previewSettings,
                                           yuvBuffers[i], false, true));
        }
        int32_t accepted = 0;
        CHECK_TRUE(session->processCaptureRequest(requests, {}, &accepted).isOk() && accepted == 3,
                   "flush test submit failed");
        const auto start = std::chrono::steady_clock::now();
        CHECK_TRUE(session->flush().isOk(), "flush failed");
        const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                                     std::chrono::steady_clock::now() - start)
                                     .count();
        printf("flush elapsed=%lldms\n", static_cast<long long>(elapsed));
        for (int i = 0; i < 3; ++i) {
            StoredResult result;
            CHECK_TRUE(callback->WaitForResult(120 + i, 2000, &result),
                       "flush did not return frame %d", 120 + i);
        }
        CaptureRequest after = MakeRequest(130, 0, yuvBuffers[0].bufferId, previewSettings,
                                           yuvBuffers[0], false, true);
        CHECK_TRUE(SubmitOne(session, std::move(after), &accepted).isOk() && accepted == 1,
                   "request after flush failed");
        StoredResult result;
        CHECK_TRUE(WaitAndCheckResult(callback.get(), 130, &result), "post-flush frame");
    }

    // JPEG stream and CameraBlob footer.
    {
        Stream jpegStream;
        StreamConfiguration jpegConfig;
        const int32_t jpegCapacity = 4 * 1024 * 1024;
        BuildStreamConfig(640, 480, PixelFormat::BLOB, Dataspace::JFIF,
                          BufferUsage::CPU_READ_OFTEN, jpegCapacity, &jpegStream, &jpegConfig);
        jpegConfig.sessionParams = previewSettings;
        std::vector<HalStream> jpegStreams;
        CHECK_TRUE(session->configureStreams(jpegConfig, &jpegStreams).isOk() &&
                           jpegStreams.size() == 1,
                   "configure JPEG failed");
        TestBuffer jpegBuffer;
        const uint64_t jpegUsage = static_cast<uint64_t>(jpegStreams[0].producerUsage) |
                                   static_cast<uint64_t>(BufferUsage::CPU_READ_OFTEN);
        CHECK_TRUE(AllocateBuffer(static_cast<uint32_t>(jpegCapacity), 1,
                                  PixelFormat::BLOB, jpegUsage, 1, jpegCapacity, &jpegBuffer),
                   "allocate JPEG buffer");
        CameraMetadata stillSettings;
        CHECK_TRUE(session->constructDefaultRequestSettings(RequestTemplate::STILL_CAPTURE,
                                                            &stillSettings)
                           .isOk(),
                   "still template");
        CaptureRequest request = MakeRequest(140, 0, jpegBuffer.bufferId, stillSettings,
                                             jpegBuffer, true, false);
        int32_t accepted = 0;
        CHECK_TRUE(SubmitOne(session, std::move(request), &accepted).isOk() && accepted == 1,
                   "JPEG request failed");
        StoredResult result;
        CHECK_TRUE(WaitAndCheckResult(callback.get(), 140, &result), "JPEG result");
        CHECK_TRUE(InspectJpeg(jpegBuffer, jpegCapacity), "JPEG footer check failed");
        FreeBuffer(&jpegBuffer);
    }

    // Preview YUV + JPEG in one request (standard still capture combination).
    {
        Stream yuvStream{};
        Stream jpegStream{};
        StreamConfiguration comboConfig;
        const int32_t jpegCapacity = 4 * 1024 * 1024;
        yuvStream.id = 10;
        yuvStream.streamType = StreamType::OUTPUT;
        yuvStream.width = 640;
        yuvStream.height = 480;
        yuvStream.format = PixelFormat::YCBCR_420_888;
        yuvStream.dataSpace = Dataspace::UNKNOWN;
        yuvStream.usage = BufferUsage::COMPOSER_OVERLAY;
        yuvStream.rotation = StreamRotation::ROTATION_0;
        yuvStream.groupId = -1;
        jpegStream = yuvStream;
        jpegStream.id = 11;
        jpegStream.width = 1280;
        jpegStream.height = 720;
        jpegStream.format = PixelFormat::BLOB;
        jpegStream.dataSpace = Dataspace::JFIF;
        jpegStream.usage = BufferUsage::CPU_READ_OFTEN;
        jpegStream.bufferSize = jpegCapacity;
        comboConfig.operationMode = StreamConfigurationMode::NORMAL_MODE;
        comboConfig.streams = {yuvStream, jpegStream};
        comboConfig.streamConfigCounter = 2;
        std::vector<HalStream> comboStreams;
        CHECK_TRUE(session->configureStreams(comboConfig, &comboStreams).isOk() &&
                           comboStreams.size() == 2,
                   "configure YUV+JPEG failed");
        TestBuffer comboYuv;
        TestBuffer comboJpeg;
        const uint64_t comboYuvUsage =
                static_cast<uint64_t>(comboStreams[0].producerUsage) |
                static_cast<uint64_t>(BufferUsage::CPU_READ_OFTEN) |
                static_cast<uint64_t>(BufferUsage::COMPOSER_OVERLAY);
        const uint64_t comboJpegUsage =
                static_cast<uint64_t>(comboStreams[1].producerUsage) |
                static_cast<uint64_t>(BufferUsage::CPU_READ_OFTEN);
        CHECK_TRUE(AllocateBuffer(640, 480, comboStreams[0].overrideFormat, comboYuvUsage, 1, 0,
                                  &comboYuv),
                   "allocate combo YUV buffer");
        CHECK_TRUE(AllocateBuffer(static_cast<uint32_t>(jpegCapacity), 1,
                                  PixelFormat::BLOB, comboJpegUsage, 2, jpegCapacity, &comboJpeg),
                   "allocate combo JPEG buffer");
        CameraMetadata stillSettings;
        CHECK_TRUE(session->constructDefaultRequestSettings(RequestTemplate::STILL_CAPTURE,
                                                            &stillSettings)
                           .isOk(),
                   "combo still template");
        CaptureRequest request{};
        request.frameNumber = 150;
        request.settings = stillSettings;
        request.inputBuffer.streamId = -1;
        StreamBuffer yuvBuffer{};
        yuvBuffer.streamId = 10;
        yuvBuffer.bufferId = 1;
        yuvBuffer.buffer = ::android::dupToAidl(comboYuv.handle);
        yuvBuffer.status = BufferStatus::OK;
        StreamBuffer jpegBuffer{};
        jpegBuffer.streamId = 11;
        jpegBuffer.bufferId = 2;
        jpegBuffer.buffer = ::android::dupToAidl(comboJpeg.handle);
        jpegBuffer.status = BufferStatus::OK;
        request.outputBuffers.reserve(2);
        request.outputBuffers.push_back(std::move(yuvBuffer));
        request.outputBuffers.push_back(std::move(jpegBuffer));
        int32_t accepted = 0;
        CHECK_TRUE(SubmitOne(session, std::move(request), &accepted).isOk() && accepted == 1,
                   "YUV+JPEG request failed");
        StoredResult result;
        CHECK_TRUE(callback->WaitForResult(150, 5000, &result), "YUV+JPEG result timeout");
        CHECK_TRUE(result.outputBuffers.size() == 2, "YUV+JPEG result buffer count %zu",
                   result.outputBuffers.size());
        for (StoredBuffer& out : result.outputBuffers) {
            CHECK_TRUE(out.status == BufferStatus::OK, "combo stream %d failed", out.streamId);
            CHECK_TRUE(WaitReleaseFence(out.releaseFence), "combo stream %d fence failed",
                       out.streamId);
        }
        CHECK_TRUE(InspectYuv(comboYuv, 640, 480), "inspect combo YUV failed");
        CHECK_TRUE(InspectJpeg(comboJpeg, jpegCapacity), "inspect combo JPEG failed");
        FreeBuffer(&comboJpeg);
        FreeBuffer(&comboYuv);
    }

    // switchToOffline without retained streams flushes and returns to an
    // unconfigured but reusable session.
    {
        CameraOfflineSessionInfo info;
        std::shared_ptr<::aidl::android::hardware::camera::device::ICameraOfflineSession> offline;
        CHECK_TRUE(session->switchToOffline({}, &info, &offline).isOk() && offline == nullptr,
                   "switchToOffline empty failed");
        int32_t accepted = 0;
        CHECK_TRUE(session->processCaptureRequest({}, {}, &accepted).isOk() && accepted == 0,
                   "empty request after switchToOffline failed");
    }

    // Contract helpers.
    CHECK_TRUE(session->signalStreamFlush({0}, 0).isOk(), "signalStreamFlush fresh");
    CHECK_TRUE(session->signalStreamFlush({0}, -1).isOk(), "signalStreamFlush stale");
    CHECK_TRUE(session->repeatingRequestEnd(140, {0}).isOk(), "repeatingRequestEnd");
    {
        CameraOfflineSessionInfo info;
        std::shared_ptr<::aidl::android::hardware::camera::device::ICameraOfflineSession> offline;
        CHECK_TRUE(session->switchToOffline({0}, &info, &offline).getServiceSpecificError() ==
                           static_cast<int32_t>(Status::ILLEGAL_ARGUMENT),
                   "switchToOffline with keep stream should fail");
    }

    CHECK_TRUE(session->close().isOk(), "close failed");
    CHECK_TRUE(session->processCaptureRequest({}, {}, nullptr).getServiceSpecificError() ==
                       static_cast<int32_t>(Status::ILLEGAL_ARGUMENT),
               "null accepted output should be ILLEGAL_ARGUMENT");
    int32_t accepted = 0;
    CHECK_TRUE(session->processCaptureRequest({}, {}, &accepted).getServiceSpecificError() ==
                       static_cast<int32_t>(Status::INTERNAL_ERROR),
               "closed session should return INTERNAL_ERROR");

    for (TestBuffer& buffer : yuvBuffers) {
        FreeBuffer(&buffer);
    }

    // Reopen both cameras and verify the mutual-exclusion lease is released.
    for (int i = 0; i < 5; ++i) {
        for (const auto& device : {rear, front}) {
            std::shared_ptr<ICameraDeviceSession> reopened;
            CHECK_TRUE(device->open(callback, &reopened).isOk() &&
                               reopened,
                       "reopen %d failed", i);
            CHECK_TRUE(reopened->close().isOk(), "reopen close failed");
        }
    }

    printf("PASS session smoke\n");
    return 0;
}

#undef CHECK_TRUE

}  // namespace
}  // namespace pvhk4

int main() {
    return pvhk4::Run();
}
