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

#include "BufferCache.h"

#include <aidlcommonsupport/NativeHandle.h>
#include <log/log.h>

namespace pvhk4 {

void CachedBuffer::release() {
    if (cache != nullptr) {
        cache->releaseOne(this);
    }
}

BufferCache::~BufferCache() {
    freeAll();
}

void BufferCache::freeHandleLocked(buffer_handle_t handle) {
    if (handle != nullptr) {
        importer_.freeBuffer(handle);
    }
}

bool BufferCache::acquire(int32_t streamId, int64_t bufferId, const NativeHandle& wireHandle,
                          std::shared_ptr<CachedBuffer>* out, std::string* error) {
    auto fail = [&](const char* message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    if (out == nullptr) {
        return fail("null cached buffer output");
    }
    *out = nullptr;
    if (streamId < 0 || bufferId <= 0) {
        return fail("invalid stream/buffer id");
    }
    const Key key{streamId, bufferId};
    const bool handleEmpty = ::android::isAidlNativeHandleEmpty(wireHandle);

    std::lock_guard<std::mutex> lock(mutex_);
    auto it = buffers_.find(key);
    if (it != buffers_.end()) {
        if (!handleEmpty) {
            return fail("buffer id already cached with a different handle");
        }
        it->second->inFlight.fetch_add(1);
        *out = it->second;
        return true;
    }
    if (handleEmpty) {
        return fail("first submission of buffer id has an empty handle");
    }

    native_handle_t* temporary = ::android::makeFromAidl(wireHandle);
    if (temporary == nullptr) {
        return fail("failed to import AIDL native handle");
    }
    buffer_handle_t imported = temporary;
    if (!importer_.importBuffer(imported) || imported == nullptr) {
        native_handle_delete(temporary);
        return fail("gralloc importBuffer failed");
    }
    native_handle_delete(temporary);

    auto cached = std::make_shared<CachedBuffer>();
    cached->cache = this;
    cached->handle = imported;
    cached->streamId = streamId;
    cached->bufferId = bufferId;
    cached->inFlight.store(1);
    buffers_.emplace(key, cached);
    *out = std::move(cached);
    return true;
}

bool BufferCache::contains(int32_t streamId, int64_t bufferId) const {
    const Key key{streamId, bufferId};
    std::lock_guard<std::mutex> lock(mutex_);
    return buffers_.find(key) != buffers_.end();
}

void BufferCache::maybeFree(CachedBuffer* buffer) {
    if (buffer == nullptr) {
        return;
    }
    buffer_handle_t toFree = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (buffer->pendingFree.load() && buffer->inFlight.load() == 0) {
            toFree = buffer->handle;
            buffer->handle = nullptr;
        }
    }
    if (toFree != nullptr) {
        importer_.freeBuffer(toFree);
    }
}

void BufferCache::releaseOne(CachedBuffer* buffer) {
    if (buffer == nullptr) {
        return;
    }
    const int previous = buffer->inFlight.fetch_sub(1);
    if (previous <= 0) {
        buffer->inFlight.store(0);
        ALOGE("pvhk4.camera: buffer in-flight underflow for stream %d id %lld",
              buffer->streamId, static_cast<long long>(buffer->bufferId));
        return;
    }
    if (previous == 1) {
        maybeFree(buffer);
    }
}

void BufferCache::removeBuffer(int32_t streamId, int64_t bufferId) {
    const Key key{streamId, bufferId};
    std::shared_ptr<CachedBuffer> removed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = buffers_.find(key);
        if (it == buffers_.end()) {
            return;
        }
        removed = it->second;
        buffers_.erase(it);
    }
    removed->pendingFree.store(true);
    if (removed->inFlight.load() == 0) {
        maybeFree(removed.get());
    }
}

void BufferCache::removeStream(int32_t streamId) {
    std::vector<std::shared_ptr<CachedBuffer>> removed;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = buffers_.begin(); it != buffers_.end();) {
            if (it->first.streamId == streamId) {
                removed.push_back(it->second);
                it = buffers_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (const auto& buffer : removed) {
        buffer->pendingFree.store(true);
        if (buffer->inFlight.load() == 0) {
            maybeFree(buffer.get());
        }
    }
}

void BufferCache::freeAll() {
    std::vector<std::shared_ptr<CachedBuffer>> all;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        all.reserve(buffers_.size());
        for (auto& [key, buffer] : buffers_) {
            all.push_back(buffer);
        }
        buffers_.clear();
    }
    for (const auto& buffer : all) {
        buffer->pendingFree.store(true);
        if (buffer->inFlight.load() == 0) {
            maybeFree(buffer.get());
        }
    }
}

}  // namespace pvhk4
