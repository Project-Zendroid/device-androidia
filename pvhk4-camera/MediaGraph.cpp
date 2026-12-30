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

#include "MediaGraph.h"

#include <dirent.h>
#include <fcntl.h>
#include <linux/media-bus-format.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <cctype>
#include <cerrno>
#include <cstring>
#include <log/log.h>

namespace pvhk4 {
namespace {

constexpr uint32_t kMediaEntityFlagNext = MEDIA_ENT_ID_FLAG_NEXT;
constexpr uint32_t kMediaEntityFlagMask = ~kMediaEntityFlagNext;
constexpr size_t kMaxEntities = 512;

std::string DescribeErrno(const char* what) {
    return std::string(what) + ": " + strerror(errno) + " (" + std::to_string(errno) + ")";
}

bool IsIpu6Device(const media_device_info& info) {
    std::string combined(info.driver);
    combined.push_back(' ');
    combined += info.model;
    for (char& c : combined) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return combined.find("ipu6") != std::string::npos ||
           combined.find("intel ipu") != std::string::npos;
}

bool EndsWithPort(const char* name, uint32_t port) {
    const std::string s(name);
    const size_t pos = s.find_last_of(' ');
    if (pos == std::string::npos) {
        return false;
    }
    return s.substr(pos + 1) == std::to_string(port);
}

bool NameStartsWith(const char* name, const char* prefix) {
    return strncmp(name, prefix, strlen(prefix)) == 0;
}

}  // namespace

MediaGraph::~MediaGraph() {
    close();
}

bool MediaGraph::resolve(const SensorProfile& profile, Resolution* out, std::string* error) {
    auto fail = [&](const std::string& message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    if (out == nullptr) {
        return fail("null resolution");
    }
    *out = Resolution{};

    bool found = false;
    std::string lastError;
    for (int i = 0; i < 16 && !found; ++i) {
        const std::string mediaPath = "/dev/media" + std::to_string(i);
        int fd = ::open(mediaPath.c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            lastError = DescribeErrno(("open " + mediaPath).c_str());
            continue;
        }
        media_device_info info{};
        if (::ioctl(fd, MEDIA_IOC_DEVICE_INFO, &info) < 0) {
            lastError = DescribeErrno(("MEDIA_IOC_DEVICE_INFO " + mediaPath).c_str());
            ::close(fd);
            continue;
        }
        if (!IsIpu6Device(info)) {
            ::close(fd);
            continue;
        }

        std::vector<Entity> entities;
        entities.reserve(128);
        media_entity_desc desc{};
        while (entities.size() < kMaxEntities) {
            desc.id = (desc.id & kMediaEntityFlagMask) | kMediaEntityFlagNext;
            if (::ioctl(fd, MEDIA_IOC_ENUM_ENTITIES, &desc) < 0) {
                if (errno == EINVAL) {
                    break;
                }
                lastError = DescribeErrno(("MEDIA_IOC_ENUM_ENTITIES " + mediaPath).c_str());
                break;
            }
            Entity e;
            e.desc = desc;
            e.desc.id &= kMediaEntityFlagMask;
            entities.push_back(e);
        }
        if (entities.empty()) {
            lastError = "no media entities in " + mediaPath;
            ::close(fd);
            continue;
        }

        // Enumerate links and pads in a second pass so all entity IDs are known.
        bool topologyOk = true;
        for (Entity& e : entities) {
            if (e.desc.links > 0) {
                e.links.resize(e.desc.links);
            }
            if (e.desc.pads > 0) {
                e.pads.resize(e.desc.pads);
            }
            if (e.links.empty() && e.pads.empty()) {
                continue;
            }
            media_links_enum query{};
            query.entity = e.desc.id;
            query.links = e.links.empty() ? nullptr : e.links.data();
            query.pads = e.pads.empty() ? nullptr : e.pads.data();
            if (::ioctl(fd, MEDIA_IOC_ENUM_LINKS, &query) < 0) {
                lastError = DescribeErrno(("MEDIA_IOC_ENUM_LINKS " + mediaPath).c_str());
                topologyOk = false;
                break;
            }
        }
        if (!topologyOk) {
            ::close(fd);
            continue;
        }

        auto findEntityById = [&](uint32_t id) -> Entity* {
            for (Entity& e : entities) {
                if (e.desc.id == id) {
                    return &e;
                }
            }
            return nullptr;
        };

        Entity* sensor = nullptr;
        for (Entity& e : entities) {
            if (NameStartsWith(e.desc.name, profile.entityPrefix)) {
                if (sensor != nullptr && sensor->desc.id != e.desc.id) {
                    lastError = "multiple matching sensor entities for " + std::string(profile.entityPrefix);
                    topologyOk = false;
                    break;
                }
                sensor = &e;
            }
        }
        if (!topologyOk) {
            ::close(fd);
            continue;
        }
        if (sensor == nullptr || sensor->desc.pads == 0) {
            lastError = "missing sensor entity prefix " + std::string(profile.entityPrefix);
            ::close(fd);
            continue;
        }

        // Sensor pad 0 must be wired to the expected immutable CSI2 receiver.
        const media_link_desc* sensorLink = nullptr;
        for (const media_link_desc& l : sensor->links) {
            if (l.source.entity == sensor->desc.id && l.source.index == 0) {
                sensorLink = &l;
                break;
            }
        }
        if (sensorLink == nullptr) {
            lastError = "sensor has no pad 0 output link: " + std::string(sensor->desc.name);
            ::close(fd);
            continue;
        }
        Entity* csi = findEntityById(sensorLink->sink.entity);
        if (csi == nullptr || strstr(csi->desc.name, "Intel IPU6 CSI2") == nullptr) {
            lastError = "sensor link does not reach an IPU6 CSI2 entity";
            ::close(fd);
            continue;
        }
        if (!EndsWithPort(csi->desc.name, profile.csiPort)) {
            lastError = "sensor " + std::string(sensor->desc.name) + " routed to " +
                        std::string(csi->desc.name) + ", expected CSI2 port " +
                        std::to_string(profile.csiPort);
            ::close(fd);
            continue;
        }
        if ((sensorLink->flags & MEDIA_LNK_FL_ENABLED) == 0) {
            lastError = "sensor -> CSI2 link is disabled: " + std::string(sensor->desc.name);
            ::close(fd);
            continue;
        }
        if (csi->desc.pads < 2) {
            lastError = "CSI2 entity lacks source pad 1: " + std::string(csi->desc.name);
            ::close(fd);
            continue;
        }

        // CSI2 source pad 1 fans out to several capture nodes. The driver leaves
        // one link enabled by default (the correct one in the A1/A3 probe). If
        // none is enabled, select the deterministic capture for this CSI port.
        const media_link_desc* chosen = nullptr;
        int enabledCount = 0;
        for (const media_link_desc& l : csi->links) {
            if (l.source.entity != csi->desc.id || l.source.index != 1) {
                continue;
            }
            Entity* sink = findEntityById(l.sink.entity);
            if (sink == nullptr || strstr(sink->desc.name, "ISYS Capture") == nullptr) {
                continue;
            }
            if (l.flags & MEDIA_LNK_FL_ENABLED) {
                ++enabledCount;
                chosen = &l;
            }
        }
        if (enabledCount > 1) {
            lastError = "multiple enabled CSI source 1 -> ISYS Capture links on " +
                        std::string(csi->desc.name);
            ::close(fd);
            continue;
        }
        if (enabledCount == 0) {
            const std::string expectedCapture =
                    "Intel IPU6 ISYS Capture " + std::to_string(profile.csiPort * 8);
            for (const media_link_desc& l : csi->links) {
                if (l.source.entity != csi->desc.id || l.source.index != 1) {
                    continue;
                }
                Entity* sink = findEntityById(l.sink.entity);
                if (sink != nullptr && expectedCapture == sink->desc.name) {
                    chosen = &l;
                    break;
                }
            }
            if (chosen == nullptr) {
                lastError = "no ISYS Capture link found for " + expectedCapture;
                ::close(fd);
                continue;
            }
            if (chosen->flags & MEDIA_LNK_FL_IMMUTABLE) {
                lastError = "expected capture link is disabled and immutable";
                ::close(fd);
                continue;
            }
        }
        Entity* capture = findEntityById(chosen->sink.entity);
        if (capture == nullptr) {
            lastError = "capture entity vanished";
            ::close(fd);
            continue;
        }

        Resolution candidate;
        candidate.mediaFd = fd;
        candidate.mediaPath = mediaPath;
        candidate.sensor = sensor->desc;
        candidate.csi = csi->desc;
        candidate.capture = capture->desc;
        candidate.captureLink = *chosen;
        candidate.sensorPad = 0;
        candidate.csiSinkPad = sensorLink->sink.index;
        candidate.csiSourcePad = 1;

        std::string nodeError;
        if (!findNodeForEntity(candidate.sensor, true, &candidate.sensorNode, &nodeError) ||
            !findNodeForEntity(candidate.csi, true, &candidate.csiNode, &nodeError) ||
            !findNodeForEntity(candidate.capture, false, &candidate.captureNode, &nodeError)) {
            lastError = nodeError;
            ::close(fd);
            continue;
        }

        *out = std::move(candidate);
        out->mediaFd = -1;  // resolve() does not transfer ownership
        ::close(fd);
        found = true;
    }

    if (!found) {
        if (!lastError.empty()) {
            return fail(lastError);
        }
        return fail("no IPU6 media device found");
    }
    return true;
}

bool MediaGraph::findNodeForEntity(const media_entity_desc& entity, bool preferSubdev,
                                   std::string* path, std::string* error) {
    if (path == nullptr) {
        if (error != nullptr) {
            *error = "null node path";
        }
        return false;
    }
    path->clear();
    DIR* dir = ::opendir("/dev");
    if (dir == nullptr) {
        if (error != nullptr) {
            *error = DescribeErrno("opendir /dev");
        }
        return false;
    }
    std::string prefix = preferSubdev ? "v4l-subdev" : "video";
    std::string fallback;
    struct dirent* entry = nullptr;
    while ((entry = ::readdir(dir)) != nullptr) {
        if (entry->d_name[0] == '.') {
            continue;
        }
        const std::string candidate = std::string("/dev/") + entry->d_name;
        struct stat st{};
        if (::stat(candidate.c_str(), &st) != 0 || !S_ISCHR(st.st_mode)) {
            continue;
        }
        if (major(st.st_rdev) != entity.dev.major || minor(st.st_rdev) != entity.dev.minor) {
            continue;
        }
        if (strncmp(entry->d_name, prefix.c_str(), prefix.size()) == 0) {
            *path = candidate;
            break;
        }
        if (fallback.empty()) {
            fallback = candidate;
        }
    }
    ::closedir(dir);
    if (path->empty() && !fallback.empty()) {
        *path = fallback;
    }
    if (path->empty()) {
        if (error != nullptr) {
            std::string msg = "no /dev node for " + std::string(entity.name) + " (" +
                              std::to_string(entity.dev.major) + ":" +
                              std::to_string(entity.dev.minor) + ")";
            *error = msg;
        }
        return false;
    }
    return true;
}

bool MediaGraph::probe(const SensorProfile& profile, std::string* error) {
    Resolution resolution;
    if (!resolve(profile, &resolution, error)) {
        return false;
    }
    if (resolution.sensorNode.empty() || resolution.csiNode.empty() ||
        resolution.captureNode.empty()) {
        if (error != nullptr) {
            *error = "resolved graph has missing device nodes";
        }
        return false;
    }
    return true;
}

bool MediaGraph::openNode(const std::string& path, uint32_t expectedMajor, uint32_t expectedMinor,
                          int flags, int* fd, std::string* error) {
    if (fd == nullptr) {
        if (error != nullptr) {
            *error = "null fd";
        }
        return false;
    }
    *fd = ::open(path.c_str(), flags | O_CLOEXEC);
    if (*fd < 0) {
        if (error != nullptr) {
            *error = DescribeErrno(("open " + path).c_str());
        }
        return false;
    }
    struct stat st{};
    if (::fstat(*fd, &st) != 0 || !S_ISCHR(st.st_mode) ||
        major(st.st_rdev) != expectedMajor || minor(st.st_rdev) != expectedMinor) {
        if (error != nullptr) {
            *error = "fstat mismatch for " + path;
        }
        ::close(*fd);
        *fd = -1;
        return false;
    }
    return true;
}

bool MediaGraph::openFromResolution(const SensorProfile& profile, Resolution* resolution,
                                    std::string* error) {
    if (!resolve(profile, resolution, error)) {
        return false;
    }
    int mediaFd = ::open(resolution->mediaPath.c_str(), O_RDWR | O_CLOEXEC);
    if (mediaFd < 0) {
        if (error != nullptr) {
            *error = DescribeErrno(("open " + resolution->mediaPath).c_str());
        }
        return false;
    }
    struct stat mediaStat{};
    if (::fstat(mediaFd, &mediaStat) != 0 || !S_ISCHR(mediaStat.st_mode)) {
        if (error != nullptr) {
            *error = "fstat failed for " + resolution->mediaPath;
        }
        ::close(mediaFd);
        return false;
    }
    resolution->mediaFd = mediaFd;

    if (!openNode(resolution->sensorNode, resolution->sensor.dev.major,
                  resolution->sensor.dev.minor, O_RDWR | O_NONBLOCK, &sensorFd_, error) ||
        !openNode(resolution->csiNode, resolution->csi.dev.major, resolution->csi.dev.minor,
                  O_RDWR | O_NONBLOCK, &csiFd_, error) ||
        !openNode(resolution->captureNode, resolution->capture.dev.major,
                  resolution->capture.dev.minor, O_RDWR | O_NONBLOCK, &captureFd_, error)) {
        ::close(resolution->mediaFd);
        resolution->mediaFd = -1;
        if (sensorFd_ >= 0) {
            ::close(sensorFd_);
            sensorFd_ = -1;
        }
        if (csiFd_ >= 0) {
            ::close(csiFd_);
            csiFd_ = -1;
        }
        if (captureFd_ >= 0) {
            ::close(captureFd_);
            captureFd_ = -1;
        }
        return false;
    }

    mediaFd_ = resolution->mediaFd;
    mediaPath_ = resolution->mediaPath;
    sensorPath_ = resolution->sensorNode;
    csiPath_ = resolution->csiNode;
    capturePath_ = resolution->captureNode;
    sensorName_ = resolution->sensor.name;
    csiName_ = resolution->csi.name;
    captureName_ = resolution->capture.name;
    sensorPad_ = resolution->sensorPad;
    csiSinkPad_ = resolution->csiSinkPad;
    csiSourcePad_ = resolution->csiSourcePad;
    captureLink_ = resolution->captureLink;
    linkChanged_ = false;
    return true;
}

bool MediaGraph::open(const SensorProfile& profile, std::string* error) {
    close();
    Resolution resolution;
    if (!openFromResolution(profile, &resolution, error)) {
        close();
        return false;
    }
    ALOGI("pvhk4.camera: resolved %s -> %s -> %s (%s, %s, %s)", sensorName_.c_str(),
          csiName_.c_str(), captureName_.c_str(), sensorPath_.c_str(), csiPath_.c_str(),
          capturePath_.c_str());
    return true;
}

bool MediaGraph::enableCaptureLink(std::string* error) {
    if (mediaFd_ < 0) {
        if (error != nullptr) {
            *error = "media graph is not open";
        }
        return false;
    }
    if (captureLink_.flags & MEDIA_LNK_FL_ENABLED) {
        return true;
    }
    if (captureLink_.flags & MEDIA_LNK_FL_IMMUTABLE) {
        if (error != nullptr) {
            *error = "CSI capture link is immutable and disabled";
        }
        return false;
    }
    media_link_desc link = captureLink_;
    link.flags |= MEDIA_LNK_FL_ENABLED;
    if (::ioctl(mediaFd_, MEDIA_IOC_SETUP_LINK, &link) < 0) {
        if (error != nullptr) {
            *error = DescribeErrno("MEDIA_IOC_SETUP_LINK enable");
        }
        return false;
    }
    captureLink_ = link;
    linkChanged_ = true;
    return true;
}

void MediaGraph::close() {
    if (mediaFd_ >= 0 && linkChanged_) {
        media_link_desc link = captureLink_;
        link.flags &= ~MEDIA_LNK_FL_ENABLED;
        if (::ioctl(mediaFd_, MEDIA_IOC_SETUP_LINK, &link) < 0) {
            ALOGW("pvhk4.camera: failed to restore CSI capture link: %s", strerror(errno));
        }
        linkChanged_ = false;
    }
    if (captureFd_ >= 0) {
        ::close(captureFd_);
        captureFd_ = -1;
    }
    if (csiFd_ >= 0) {
        ::close(csiFd_);
        csiFd_ = -1;
    }
    if (sensorFd_ >= 0) {
        ::close(sensorFd_);
        sensorFd_ = -1;
    }
    if (mediaFd_ >= 0) {
        ::close(mediaFd_);
        mediaFd_ = -1;
    }
    mediaPath_.clear();
    sensorPath_.clear();
    csiPath_.clear();
    capturePath_.clear();
    sensorName_.clear();
    csiName_.clear();
    captureName_.clear();
    captureLink_ = media_link_desc{};
    sensorPad_ = 0;
    csiSinkPad_ = 0;
    csiSourcePad_ = 1;
}

bool MediaGraph::setSubdevFormat(int fd, uint32_t pad, uint32_t width, uint32_t height,
                                 uint32_t* busCode, std::string* error) {
    if (fd < 0) {
        if (error != nullptr) {
            *error = "invalid subdev fd";
        }
        return false;
    }
    v4l2_subdev_format fmt{};
    fmt.which = V4L2_SUBDEV_FORMAT_ACTIVE;
    fmt.pad = pad;
    fmt.format.width = width;
    fmt.format.height = height;
    fmt.format.field = V4L2_FIELD_NONE;
    if (busCode != nullptr && *busCode != 0) {
        fmt.format.code = *busCode;
    }
    if (::ioctl(fd, VIDIOC_SUBDEV_S_FMT, &fmt) < 0) {
        if (error != nullptr) {
            *error = DescribeErrno("VIDIOC_SUBDEV_S_FMT");
        }
        return false;
    }
    if (busCode != nullptr) {
        *busCode = fmt.format.code;
    }
    if (fmt.format.width != width || fmt.format.height != height) {
        if (error != nullptr) {
            *error = "subdev did not accept requested format";
        }
        return false;
    }
    return true;
}

bool MediaGraph::getSubdevFormat(int fd, uint32_t pad, uint32_t* width, uint32_t* height,
                                 uint32_t* busCode, std::string* error) {
    if (fd < 0 || width == nullptr || height == nullptr || busCode == nullptr) {
        if (error != nullptr) {
            *error = "invalid argument to getSubdevFormat";
        }
        return false;
    }
    v4l2_subdev_format fmt{};
    fmt.which = V4L2_SUBDEV_FORMAT_ACTIVE;
    fmt.pad = pad;
    if (::ioctl(fd, VIDIOC_SUBDEV_G_FMT, &fmt) < 0) {
        if (error != nullptr) {
            *error = DescribeErrno("VIDIOC_SUBDEV_G_FMT");
        }
        return false;
    }
    *width = fmt.format.width;
    *height = fmt.format.height;
    *busCode = fmt.format.code;
    return true;
}

}  // namespace pvhk4
