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
#include <unordered_map>
#include <vector>

#include <aidl/android/hardware/camera/common/Status.h>
#include <aidl/android/hardware/common/NativeHandle.h>
#include <HandleImporter.h>

namespace pvhk4 {

using ::aidl::android::hardware::camera::common::Status;
using ::aidl::android::hardware::common::NativeHandle;

class BufferCache;

struct CachedBuffer {
    BufferCache* cache = nullptr;
    buffer_handle_t handle = nullptr;
    int32_t streamId = -1;
    int64_t bufferId = 0;
    std::atomic<int> inFlight{0};
    std::atomic<bool> pendingFree{false};

    void release();
};

class BufferCache {
  public:
    BufferCache() = default;
    ~BufferCache();

    BufferCache(const BufferCache&) = delete;
    BufferCache& operator=(const BufferCache&) = delete;

    // Resolves a request buffer. On first use wireHandle must be non-empty and
    // is imported into the gralloc mapper; later uses may be empty and lookup
    // the existing cache entry. On success the returned CachedBuffer has one
    // in-flight reference that the caller must release().
    bool acquire(int32_t streamId, int64_t bufferId, const NativeHandle& wireHandle,
                 std::shared_ptr<CachedBuffer>* out, std::string* error);

    bool contains(int32_t streamId, int64_t bufferId) const;
    void removeBuffer(int32_t streamId, int64_t bufferId);
    void removeStream(int32_t streamId);
    void freeAll();

    ::android::hardware::camera::common::helper::HandleImporter& importer() {
        return importer_;
    }

  private:
    friend struct CachedBuffer;

    struct Key {
        int32_t streamId;
        int64_t bufferId;
        bool operator==(const Key& other) const {
            return streamId == other.streamId && bufferId == other.bufferId;
        }
    };
    struct KeyHash {
        size_t operator()(const Key& key) const {
            const uint64_t a = static_cast<uint64_t>(static_cast<uint32_t>(key.streamId));
            const uint64_t b = static_cast<uint64_t>(key.bufferId);
            return std::hash<uint64_t>{}((a * 0x9e3779b97f4a7c15ULL) ^ b);
        }
    };

    void releaseOne(CachedBuffer* buffer);
    void freeHandleLocked(buffer_handle_t handle);
    void maybeFree(CachedBuffer* buffer);

    mutable std::mutex mutex_;
    ::android::hardware::camera::common::helper::HandleImporter importer_;
    std::unordered_map<Key, std::shared_ptr<CachedBuffer>, KeyHash> buffers_;
};

}  // namespace pvhk4
