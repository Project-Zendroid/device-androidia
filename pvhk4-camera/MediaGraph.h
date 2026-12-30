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

#include <linux/media.h>
#include <linux/v4l2-subdev.h>

#include <cstdint>
#include <string>
#include <vector>

#include "SensorProfiles.h"

namespace pvhk4 {

// Resolves one sensor's IPU6 media graph and owns the media/subdev/video fds
// for a capture pipeline. Node numbers are never hard-coded: entities are
// matched by name and their major/minor is mapped to /dev nodes at runtime.
class MediaGraph {
  public:
    MediaGraph() = default;
    ~MediaGraph();

    MediaGraph(const MediaGraph&) = delete;
    MediaGraph& operator=(const MediaGraph&) = delete;

    // Checks that the media graph and all required device nodes are present
    // without opening the sensor or capture nodes (so it does not touch sensor
    // power state).
    static bool probe(const SensorProfile& profile, std::string* error);

    // Re-resolves and opens media, sensor subdev, CSI2 subdev and capture video
    // node for a session. Any partially opened state is released on failure.
    bool open(const SensorProfile& profile, std::string* error);

    // Restores and releases all fds. Idempotent.
    void close();

    // Enables the variable CSI source pad 1 -> ISYS Capture link if needed.
    // Only links changed by this object are restored in close().
    bool enableCaptureLink(std::string* error);

    int mediaFd() const { return mediaFd_; }
    int sensorFd() const { return sensorFd_; }
    int csiFd() const { return csiFd_; }
    int captureFd() const { return captureFd_; }

    uint32_t sensorSinkPad() const { return sensorPad_; }
    uint32_t csiSinkPad() const { return csiSinkPad_; }
    uint32_t csiSourcePad() const { return csiSourcePad_; }

    const std::string& mediaPath() const { return mediaPath_; }
    const std::string& sensorPath() const { return sensorPath_; }
    const std::string& csiPath() const { return csiPath_; }
    const std::string& capturePath() const { return capturePath_; }
    const std::string& sensorEntityName() const { return sensorName_; }
    const std::string& csiEntityName() const { return csiName_; }
    const std::string& captureEntityName() const { return captureName_; }

    static bool setSubdevFormat(int fd, uint32_t pad, uint32_t width, uint32_t height,
                                uint32_t* busCode, std::string* error);
    static bool getSubdevFormat(int fd, uint32_t pad, uint32_t* width, uint32_t* height,
                                uint32_t* busCode, std::string* error);

  private:
    struct Entity {
        media_entity_desc desc{};
        std::vector<media_pad_desc> pads;
        std::vector<media_link_desc> links;
    };

    struct Resolution {
        int mediaFd = -1;
        std::string mediaPath;
        media_entity_desc sensor{};
        media_entity_desc csi{};
        media_entity_desc capture{};
        media_link_desc captureLink{};
        std::string sensorNode;
        std::string csiNode;
        std::string captureNode;
        uint32_t sensorPad = 0;
        uint32_t csiSinkPad = 0;
        uint32_t csiSourcePad = 1;
    };

    static bool resolve(const SensorProfile& profile, Resolution* out, std::string* error);

    static bool findNodeForEntity(const media_entity_desc& entity, bool preferSubdev,
                                  std::string* path, std::string* error);
    static bool openNode(const std::string& path, uint32_t major, uint32_t minor, int flags,
                         int* fd, std::string* error);

    bool openFromResolution(const SensorProfile& profile, Resolution* resolution, std::string* error);

    int mediaFd_ = -1;
    int sensorFd_ = -1;
    int csiFd_ = -1;
    int captureFd_ = -1;
    std::string mediaPath_;
    std::string sensorPath_;
    std::string csiPath_;
    std::string capturePath_;
    std::string sensorName_;
    std::string csiName_;
    std::string captureName_;
    uint32_t sensorPad_ = 0;
    uint32_t csiSinkPad_ = 0;
    uint32_t csiSourcePad_ = 1;
    media_link_desc captureLink_{};
    bool linkChanged_ = false;
};

}  // namespace pvhk4
