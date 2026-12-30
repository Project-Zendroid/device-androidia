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

#include "Ipu6Capture.h"

#include <fcntl.h>
#include <linux/media-bus-format.h>
#include <poll.h>
#include <sys/eventfd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstring>
#include <log/log.h>
#include <utility>

namespace pvhk4 {
namespace {

std::string ErrnoString(const char* what) {
    return std::string(what) + ": " + strerror(errno) + " (" + std::to_string(errno) + ")";
}

int64_t SteadyNowMs() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
}

}  // namespace

Ipu6Capture::DequeuedRaw::DequeuedRaw(DequeuedRaw&& other) noexcept
    : owner_(std::exchange(other.owner_, nullptr)), index_(other.index_), view_(other.view_) {}

Ipu6Capture::DequeuedRaw& Ipu6Capture::DequeuedRaw::operator=(DequeuedRaw&& other) noexcept {
    if (this != &other) {
        release();
        owner_ = std::exchange(other.owner_, nullptr);
        index_ = other.index_;
        view_ = other.view_;
    }
    return *this;
}

Ipu6Capture::DequeuedRaw::~DequeuedRaw() {
    release();
}

bool Ipu6Capture::DequeuedRaw::release(std::string* error) {
    if (owner_ == nullptr) {
        return true;
    }
    Ipu6Capture* owner = std::exchange(owner_, nullptr);
    return owner->requeue(index_, error);
}

Ipu6Capture::~Ipu6Capture() {
    stop();
}

bool Ipu6Capture::configure(const SensorProfile& profile, const SensorMode& mode,
                            std::string* error) {
    stop();
    profile_ = profile;
    mode_ = mode;

    if (!graph_.open(profile_, error)) {
        return false;
    }
    if (!graph_.enableCaptureLink(error)) {
        stop();
        return false;
    }
    if (!sensor_.configure(graph_.sensorFd(), profile_, mode_, error)) {
        stop();
        return false;
    }

    uint32_t code = MEDIA_BUS_FMT_SGRBG10_1X10;
    if (!MediaGraph::setSubdevFormat(graph_.csiFd(), graph_.csiSinkPad(), mode_.width, mode_.height,
                                     &code, error)) {
        stop();
        return false;
    }
    if (code != MEDIA_BUS_FMT_SGRBG10_1X10) {
        if (error != nullptr) {
            *error = "CSI sink bus format is not SGRBG10";
        }
        stop();
        return false;
    }
    uint32_t outWidth = 0;
    uint32_t outHeight = 0;
    uint32_t outCode = 0;
    if (!MediaGraph::getSubdevFormat(graph_.csiFd(), graph_.csiSourcePad(), &outWidth, &outHeight,
                                     &outCode, error)) {
        stop();
        return false;
    }
    if (outWidth != mode_.width || outHeight != mode_.height || outCode != code) {
        if (error != nullptr) {
            *error = "CSI source format disagrees with sensor format";
        }
        stop();
        return false;
    }

    v4l2_format fmt{};
    fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    fmt.fmt.pix.width = mode_.width;
    fmt.fmt.pix.height = mode_.height;
    fmt.fmt.pix.field = V4L2_FIELD_NONE;
    fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_SGRBG10;
    if (::ioctl(graph_.captureFd(), VIDIOC_S_FMT, &fmt) < 0) {
        if (error != nullptr) {
            *error = ErrnoString("VIDIOC_S_FMT video capture");
        }
        stop();
        return false;
    }
    pixFormat_ = fmt.fmt.pix;
    if (pixFormat_.pixelformat != V4L2_PIX_FMT_SGRBG10 || pixFormat_.width != mode_.width ||
        pixFormat_.height != mode_.height) {
        if (error != nullptr) {
            *error = "video capture node rejected BA10 format";
        }
        stop();
        return false;
    }
    if (pixFormat_.bytesperline < pixFormat_.width * 2 || pixFormat_.sizeimage == 0) {
        if (error != nullptr) {
            *error = "video capture stride/sizeimage invalid";
        }
        stop();
        return false;
    }

    v4l2_requestbuffers req{};
    req.count = 4;
    req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    req.memory = V4L2_MEMORY_MMAP;
    if (::ioctl(graph_.captureFd(), VIDIOC_REQBUFS, &req) < 0) {
        if (error != nullptr) {
            *error = ErrnoString("VIDIOC_REQBUFS");
        }
        stop();
        return false;
    }
    if (req.count == 0 || req.count > 8) {
        if (error != nullptr) {
            *error = "unexpected V4L2 buffer count " + std::to_string(req.count);
        }
        stop();
        return false;
    }
    queueCount_ = req.count;
    buffers_.assign(queueCount_, Buffer{});
    for (uint32_t i = 0; i < queueCount_; ++i) {
        v4l2_buffer b{};
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        b.index = i;
        if (::ioctl(graph_.captureFd(), VIDIOC_QUERYBUF, &b) < 0) {
            if (error != nullptr) {
                *error = ErrnoString("VIDIOC_QUERYBUF");
            }
            stop();
            return false;
        }
        if (b.length == 0) {
            if (error != nullptr) {
                *error = "V4L2 buffer has zero length";
            }
            stop();
            return false;
        }
        void* addr = ::mmap(nullptr, b.length, PROT_READ | PROT_WRITE, MAP_SHARED,
                            graph_.captureFd(), b.m.offset);
        if (addr == MAP_FAILED) {
            if (error != nullptr) {
                *error = ErrnoString("mmap V4L2 buffer");
            }
            stop();
            return false;
        }
        buffers_[i].addr = addr;
        buffers_[i].length = b.length;
        if (::ioctl(graph_.captureFd(), VIDIOC_QBUF, &b) < 0) {
            if (error != nullptr) {
                *error = ErrnoString("VIDIOC_QBUF initial");
            }
            stop();
            return false;
        }
    }

    cancelEventFd_ = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (cancelEventFd_ < 0) {
        if (error != nullptr) {
            *error = ErrnoString("eventfd");
        }
        stop();
        return false;
    }
    cancelRequested_.store(false);
    haveLastFrame_ = false;
    drainRequested_.store(false);
    lastSequence_ = 0;
    sequenceJumps_ = 0;
    haveSequence_ = false;
    dropFramesRemaining_ = 0;
    configured_ = true;
    ALOGI("pvhk4.camera: %s capture configured %ux%u stride=%u sizeimage=%u buffers=%u",
          profile_.displayName, pixFormat_.width, pixFormat_.height, pixFormat_.bytesperline,
          pixFormat_.sizeimage, queueCount_);
    return true;
}

bool Ipu6Capture::start(std::string* error) {
    if (!configured_) {
        if (error != nullptr) {
            *error = "capture is not configured";
        }
        return false;
    }
    if (streaming_) {
        return true;
    }
    clearCancel();
    drainRequested_.store(false);
    dropFramesRemaining_ = 1;  // discard the first frame after STREAMON
    lastSequence_ = 0;
    sequenceJumps_ = 0;
    haveSequence_ = false;
    haveLastFrame_ = false;
    v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    if (::ioctl(graph_.captureFd(), VIDIOC_STREAMON, &type) < 0) {
        if (error != nullptr) {
            *error = ErrnoString("VIDIOC_STREAMON");
        }
        return false;
    }
    streaming_ = true;
    ALOGI("pvhk4.camera: %s streaming on", profile_.displayName);
    return true;
}

bool Ipu6Capture::drainReadyBuffers() {
    bool drainedAny = false;
    while (streaming_) {
        v4l2_buffer b{};
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        if (::ioctl(graph_.captureFd(), VIDIOC_DQBUF, &b) < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                break;
            }
            ALOGW("pvhk4.camera: drain DQBUF failed: %s", strerror(errno));
            break;
        }
        if (b.index >= buffers_.size()) {
            ALOGE("pvhk4.camera: drain returned invalid buffer index %u", b.index);
            break;
        }
        buffers_[b.index].dequeued = true;
        if (!requeueLocked(b.index, nullptr)) {
            ALOGE("pvhk4.camera: drain failed to requeue buffer %u", b.index);
            break;
        }
        ALOGV("pvhk4.camera: drained stale raw frame seq=%u", b.sequence);
        drainedAny = true;
    }
    return drainedAny;
}

void Ipu6Capture::requestDrain() {
    drainRequested_.store(true);
}

Ipu6Capture::DequeueStatus Ipu6Capture::dequeue(int cancelFd, int timeoutMs, DequeuedRaw* out,
                                                std::string* error) {
    if (out == nullptr) {
        if (error != nullptr) {
            *error = "null dequeue output";
        }
        return DequeueStatus::kError;
    }
    *out = DequeuedRaw();
    if (!configured_) {
        if (error != nullptr) {
            *error = "capture is not configured";
        }
        return DequeueStatus::kError;
    }
    if (!streaming_ && !start(error)) {
        return DequeueStatus::kError;
    }
    if (cancelRequested_.load()) {
        return DequeueStatus::kCanceled;
    }

    if (drainRequested_.load() ||
        (haveLastFrame_ && SteadyNowMs() - lastFrameSteadyMs_ > 100)) {
        drainRequested_.store(false);
        drainReadyBuffers();
    }

    const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::milliseconds(std::max(1, timeoutMs));
    while (true) {
        if (cancelRequested_.load()) {
            return DequeueStatus::kCanceled;
        }
        const auto now = std::chrono::steady_clock::now();
        if (now >= deadline) {
            if (error != nullptr) {
                *error = "timed out waiting for V4L2 frame";
            }
            return DequeueStatus::kTimeout;
        }
        const int remainingMs = static_cast<int>(
                std::max<int64_t>(1, std::chrono::duration_cast<std::chrono::milliseconds>(
                                            deadline - now)
                                            .count()));
        pollfd pfds[3]{};
        nfds_t nfds = 0;
        pfds[nfds++] = {.fd = graph_.captureFd(), .events = POLLIN, .revents = 0};
        pfds[nfds++] = {.fd = cancelEventFd_, .events = POLLIN, .revents = 0};
        int cancelIndex = -1;
        if (cancelFd >= 0) {
            cancelIndex = static_cast<int>(nfds);
            pfds[nfds++] = {.fd = cancelFd, .events = POLLIN, .revents = 0};
        }
        const int ready = ::poll(pfds, nfds, remainingMs);
        if (ready < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (error != nullptr) {
                *error = ErrnoString("poll V4L2");
            }
            return DequeueStatus::kError;
        }
        if (ready == 0) {
            continue;
        }
        if (pfds[1].revents & POLLIN) {
            return DequeueStatus::kCanceled;
        }
        if (cancelIndex >= 0 && (pfds[cancelIndex].revents & POLLIN)) {
            return DequeueStatus::kCanceled;
        }
        if (pfds[0].revents & POLLNVAL) {
            if (error != nullptr) {
                *error = "capture fd became invalid";
            }
            return DequeueStatus::kError;
        }
        if (!(pfds[0].revents & (POLLIN | POLLERR | POLLHUP))) {
            continue;
        }

        v4l2_buffer b{};
        b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        b.memory = V4L2_MEMORY_MMAP;
        if (::ioctl(graph_.captureFd(), VIDIOC_DQBUF, &b) < 0) {
            if (errno == EAGAIN || errno == EINTR) {
                continue;
            }
            if (error != nullptr) {
                *error = ErrnoString("VIDIOC_DQBUF");
            }
            return DequeueStatus::kError;
        }
        if (b.index >= buffers_.size() || buffers_[b.index].addr == nullptr) {
            if (error != nullptr) {
                *error = "DQBUF returned invalid buffer index";
            }
            return DequeueStatus::kError;
        }
        if (b.bytesused > buffers_[b.index].length) {
            requeueLocked(b.index, nullptr);
            if (error != nullptr) {
                *error = "DQBUF bytesused exceeds mapped length";
            }
            return DequeueStatus::kError;
        }
        if (b.flags & V4L2_BUF_FLAG_ERROR) {
            requeueLocked(b.index, nullptr);
            if (error != nullptr) {
                *error = "V4L2 frame has V4L2_BUF_FLAG_ERROR";
            }
            return DequeueStatus::kError;
        }
        const uint32_t actualStride = pixFormat_.bytesperline;
        if (actualStride < pixFormat_.width * 2 ||
            b.bytesused < static_cast<uint64_t>(actualStride) * pixFormat_.height) {
            requeueLocked(b.index, nullptr);
            if (error != nullptr) {
                *error = "DQBUF frame does not cover full active area";
            }
            return DequeueStatus::kError;
        }

        if (haveSequence_ && b.sequence != lastSequence_ + 1) {
            ++sequenceJumps_;
            ALOGV("pvhk4.camera: %s sequence jump %u -> %u (jumps=%u)", profile_.displayName,
                  lastSequence_, b.sequence, sequenceJumps_);
        }
        lastSequence_ = b.sequence;
        haveSequence_ = true;
        buffers_[b.index].dequeued = true;

        RawFrameView view{};
        view.data = static_cast<const uint8_t*>(buffers_[b.index].addr);
        view.mappedLength = buffers_[b.index].length;
        view.bytesUsed = b.bytesused;
        view.width = pixFormat_.width;
        view.height = pixFormat_.height;
        view.stride = actualStride;
        view.fourcc = pixFormat_.pixelformat;
        view.sequence = b.sequence;
        view.v4l2Flags = b.flags;
        view.timestampNs = static_cast<int64_t>(b.timestamp.tv_sec) * 1000000000LL +
                           static_cast<int64_t>(b.timestamp.tv_usec) * 1000LL;

        if (dropFramesRemaining_ > 0) {
            --dropFramesRemaining_;
            requeueLocked(b.index, nullptr);
            continue;
        }

        lastFrameSteadyMs_ = SteadyNowMs();
        haveLastFrame_ = true;
        *out = DequeuedRaw(this, b.index, view);
        return DequeueStatus::kOk;
    }
}

bool Ipu6Capture::requeueLocked(uint32_t index, std::string* error) {
    if (index >= buffers_.size() || buffers_[index].addr == nullptr) {
        if (error != nullptr) {
            *error = "invalid buffer index for requeue";
        }
        return false;
    }
    if (!buffers_[index].dequeued) {
        return true;
    }
    v4l2_buffer b{};
    b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
    b.memory = V4L2_MEMORY_MMAP;
    b.index = index;
    if (streaming_ && ::ioctl(graph_.captureFd(), VIDIOC_QBUF, &b) < 0) {
        if (error != nullptr) {
            *error = ErrnoString("VIDIOC_QBUF");
        }
        return false;
    }
    buffers_[index].dequeued = false;
    return true;
}

bool Ipu6Capture::requeue(uint32_t index, std::string* error) {
    return requeueLocked(index, error);
}

bool Ipu6Capture::applySensorControls(int32_t exposureLines, int32_t analogGain,
                                      int32_t digitalGain, std::string* error) {
    const int32_t oldExposure = sensor_.exposureLines();
    const int32_t oldGain = sensor_.analogGain();
    const int32_t oldDigital = sensor_.digitalGain();
    bool ok = true;
    if (!sensor_.setExposure(exposureLines, error)) {
        ok = false;
    }
    if (!sensor_.setAnalogGain(analogGain, error)) {
        ok = false;
    }
    if (!sensor_.setDigitalGain(digitalGain, error)) {
        ok = false;
    }
    if (sensor_.exposureLines() != oldExposure || sensor_.analogGain() != oldGain ||
        sensor_.digitalGain() != oldDigital) {
        // Old completed frames in the V4L2 queue no longer describe the active
        // controls. Drop them on the next dequeue so AE/AWB feedback and result
        // metadata stay aligned with fresh frames.
        drainRequested_.store(true);
    }
    return ok;
}

bool Ipu6Capture::setFrameDurationNs(int64_t durationNs, std::string* error) {
    const int32_t oldVblank = sensor_.vblank();
    const bool ok = sensor_.setFrameDurationNs(durationNs, error);
    if (ok && sensor_.vblank() != oldVblank) {
        drainRequested_.store(true);
    }
    return ok;
}

void Ipu6Capture::requestCancel() {
    cancelRequested_.store(true);
    if (cancelEventFd_ >= 0) {
        const uint64_t one = 1;
        ssize_t unused = ::write(cancelEventFd_, &one, sizeof(one));
        (void)unused;
    }
}

void Ipu6Capture::clearCancel() {
    cancelRequested_.store(false);
    if (cancelEventFd_ >= 0) {
        uint64_t value = 0;
        while (::read(cancelEventFd_, &value, sizeof(value)) > 0) {
        }
    }
}

void Ipu6Capture::stop() {
    if (streaming_) {
        v4l2_buf_type type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        if (::ioctl(graph_.captureFd(), VIDIOC_STREAMOFF, &type) < 0) {
            ALOGW("pvhk4.camera: VIDIOC_STREAMOFF failed: %s", strerror(errno));
        }
        streaming_ = false;
    }
    for (Buffer& b : buffers_) {
        if (b.addr != nullptr) {
            ::munmap(b.addr, b.length);
            b.addr = nullptr;
        }
        b.length = 0;
        b.dequeued = false;
    }
    buffers_.clear();
    if (graph_.captureFd() >= 0) {
        v4l2_requestbuffers req{};
        req.count = 0;
        req.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        req.memory = V4L2_MEMORY_MMAP;
        if (::ioctl(graph_.captureFd(), VIDIOC_REQBUFS, &req) < 0) {
            ALOGW("pvhk4.camera: VIDIOC_REQBUFS(0) failed: %s", strerror(errno));
        }
    }
    if (cancelEventFd_ >= 0) {
        ::close(cancelEventFd_);
        cancelEventFd_ = -1;
    }
    graph_.close();
    sensor_.reset();
    queueCount_ = 0;
    pixFormat_ = v4l2_pix_format{};
    configured_ = false;
    cancelRequested_.store(false);
    haveLastFrame_ = false;
    drainRequested_.store(false);
    dropFramesRemaining_ = 0;
    lastSequence_ = 0;
    sequenceJumps_ = 0;
    haveSequence_ = false;
}

}  // namespace pvhk4
