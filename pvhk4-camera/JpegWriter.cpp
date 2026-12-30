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

#include "JpegWriter.h"

#include <setjmp.h>
#include <algorithm>
#include <cstring>
#include <memory>

#include <jpeglib.h>
#include <libyuv/convert_argb.h>
#include <log/log.h>

#include <Exif.h>
#include <aidl/android/hardware/camera/device/CameraBlob.h>
#include <system/camera_metadata.h>

#include "YuvWriter.h"

namespace pvhk4 {
namespace {

using aidl::android::hardware::camera::device::CameraBlob;
using aidl::android::hardware::camera::device::CameraBlobId;
using ExifUtils = ::android::hardware::camera::common::helper::ExifUtils;

struct JpegErrorMgr {
    jpeg_error_mgr pub;
    jmp_buf setjmpBuffer;
    char message[JMSG_LENGTH_MAX];
};

struct JpegDestMgr {
    jpeg_destination_mgr pub;
    JOCTET* buffer = nullptr;
    size_t capacity = 0;
    size_t written = 0;
};

void JpegErrorExit(j_common_ptr cinfo) {
    auto* err = reinterpret_cast<JpegErrorMgr*>(cinfo->err);
    (*cinfo->err->format_message)(cinfo, err->message);
    longjmp(err->setjmpBuffer, 1);
}

void JpegOutputMessage(j_common_ptr cinfo) {
    char buffer[JMSG_LENGTH_MAX];
    (*cinfo->err->format_message)(cinfo, buffer);
    ALOGE("pvhk4.camera: libjpeg: %s", buffer);
}

void JpegInitDestination(j_compress_ptr cinfo) {
    auto* dest = reinterpret_cast<JpegDestMgr*>(cinfo->dest);
    dest->pub.next_output_byte = dest->buffer;
    dest->pub.free_in_buffer = dest->capacity;
    dest->written = 0;
}

boolean JpegEmptyOutputBuffer(j_compress_ptr cinfo) {
    (void)cinfo;
    return FALSE;
}

void JpegTermDestination(j_compress_ptr cinfo) {
    auto* dest = reinterpret_cast<JpegDestMgr*>(cinfo->dest);
    dest->written = dest->capacity - dest->pub.free_in_buffer;
}

// Kept C-style between setjmp and longjmp so no C++ destructors are skipped.
bool EncodeArgbToJpeg(const uint8_t* argb, int width, int height, int quality,
                      const uint8_t* exifData, size_t exifSize, uint8_t* out, size_t capacity,
                      size_t* outSize, std::string* error) {
    if (argb == nullptr || out == nullptr || outSize == nullptr || width <= 0 || height <= 0 ||
        capacity == 0) {
        if (error != nullptr) {
            *error = "invalid JPEG encode arguments";
        }
        return false;
    }
    if (exifSize > 65533) {
        if (error != nullptr) {
            *error = "EXIF APP1 segment too large";
        }
        return false;
    }

    JpegErrorMgr jerr{};
    jpeg_compress_struct cinfo{};
    JpegDestMgr dest{};
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = JpegErrorExit;
    jerr.pub.output_message = JpegOutputMessage;

    if (setjmp(jerr.setjmpBuffer) != 0) {
        jpeg_destroy_compress(&cinfo);
        if (error != nullptr) {
            *error = std::string("libjpeg error: ") + jerr.message;
        }
        return false;
    }

    jpeg_create_compress(&cinfo);
    dest.buffer = reinterpret_cast<JOCTET*>(out);
    dest.capacity = capacity;
    dest.written = 0;
    dest.pub.init_destination = JpegInitDestination;
    dest.pub.empty_output_buffer = JpegEmptyOutputBuffer;
    dest.pub.term_destination = JpegTermDestination;
    cinfo.dest = &dest.pub;

    cinfo.image_width = static_cast<JDIMENSION>(width);
    cinfo.image_height = static_cast<JDIMENSION>(height);
    cinfo.input_components = 4;
    cinfo.in_color_space = JCS_EXT_BGRX;
    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, std::clamp(quality, 1, 100), TRUE);
    cinfo.dct_method = JDCT_ISLOW;
    jpeg_start_compress(&cinfo, TRUE);

    if (exifData != nullptr && exifSize > 0) {
        jpeg_write_marker(&cinfo, JPEG_APP0 + 1, static_cast<const JOCTET*>(exifData),
                          static_cast<unsigned int>(exifSize));
    }

    for (int y = 0; y < height; ++y) {
        JSAMPROW row = const_cast<JSAMPROW>(argb + static_cast<size_t>(y) * width * 4);
        if (jpeg_write_scanlines(&cinfo, &row, 1) != 1) {
            jpeg_destroy_compress(&cinfo);
            if (error != nullptr) {
                *error = "libjpeg failed to write scanline";
            }
            return false;
        }
    }
    jpeg_finish_compress(&cinfo);
    *outSize = dest.written;
    jpeg_destroy_compress(&cinfo);
    return true;
}

}  // namespace

bool JpegWriter::convertToArgb(const I420Image& image, const StreamColorConfig& color,
                               std::vector<uint8_t>* argb, std::string* error) {
    if (argb == nullptr) {
        if (error != nullptr) {
            *error = "null ARGB destination";
        }
        return false;
    }
    argb->resize(static_cast<size_t>(image.width) * image.height * 4);
    const libyuv::YuvConstants* constants = &libyuv::kYuvI601Constants;
    if (!color.bt709 && color.fullRange) {
        constants = &libyuv::kYuvJPEGConstants;
    } else if (color.bt709 && !color.fullRange) {
        constants = &libyuv::kYuvH709Constants;
    } else if (color.bt709 && color.fullRange) {
        constants = &libyuv::kYuvF709Constants;
    }
    const int res = libyuv::I420ToARGBMatrix(
            image.y.data(), static_cast<int>(image.strideY), image.u.data(),
            static_cast<int>(image.strideU), image.v.data(), static_cast<int>(image.strideV),
            argb->data(), static_cast<int>(image.width * 4), constants,
            static_cast<int>(image.width), static_cast<int>(image.height));
    if (res != 0) {
        if (error != nullptr) {
            *error = "libyuv I420ToARGBMatrix failed";
        }
        return false;
    }
    return true;
}

bool JpegWriter::prepare(const I420Image& src, const SensorProfile& profile,
                         uint32_t activeWidth, uint32_t activeHeight, int32_t cropLeft,
                         int32_t cropTop, int32_t cropRight, int32_t cropBottom, uint32_t width,
                         uint32_t height, const ControlInputs& request,
                         const CameraControls& controls, const Meta& characteristics,
                         const Meta& settings, const StreamColorConfig& color, size_t capacity,
                         std::string* error) {
    auto fail = [&](const std::string& message) {
        if (error != nullptr) {
            *error = message;
        }
        return false;
    };
    jpegSize_ = 0;
    capacity_ = capacity;
    if (capacity <= sizeof(CameraBlob)) {
        return fail("JPEG BLOB capacity is too small");
    }
    if (!YuvWriter::cropScaleI420(src, activeWidth, activeHeight, cropLeft, cropTop, cropRight,
                                  cropBottom, width, height, &main_, error)) {
        return false;
    }
    if (!convertToArgb(main_, color, &argb_, error)) {
        return false;
    }

    // Thumbnail (optional).
    std::vector<uint8_t> thumbJpeg;
    uint32_t thumbWidth = 0;
    uint32_t thumbHeight = 0;
    if (request.jpegThumbnailWidth > 0 && request.jpegThumbnailHeight > 0) {
        thumbWidth = static_cast<uint32_t>((request.jpegThumbnailWidth + 1) & ~1);
        thumbHeight = static_cast<uint32_t>((request.jpegThumbnailHeight + 1) & ~1);
        if (thumbWidth > 0 && thumbHeight > 0) {
            if (!YuvWriter::cropScaleI420(src, activeWidth, activeHeight, cropLeft, cropTop,
                                          cropRight, cropBottom, thumbWidth, thumbHeight, &thumb_,
                                          error)) {
                return fail(std::string("thumbnail scale failed: ") +
                            (error != nullptr ? *error : ""));
            }
            if (!convertToArgb(thumb_, color, &thumbArgb_, error)) {
                return false;
            }
            // APP1 itself is limited to 64 KiB, but the JPEG encoder needs a
            // full-size destination first so a high-quality/noisy thumbnail
            // does not fail before EXIF size validation can handle it.
            thumbJpeg.resize(512 * 1024);
            size_t thumbSize = 0;
            if (!EncodeArgbToJpeg(thumbArgb_.data(), static_cast<int>(thumbWidth),
                                  static_cast<int>(thumbHeight), request.jpegThumbnailQuality,
                                  nullptr, 0, thumbJpeg.data(), thumbJpeg.size(), &thumbSize,
                                  error)) {
                return fail(std::string("thumbnail JPEG encode failed: ") +
                            (error != nullptr ? *error : ""));
            }
            thumbJpeg.resize(thumbSize);
        }
    }

    // Merge request settings into a copy of the static metadata. Using
    // CameraMetadata::append() here would leave duplicate tags for every key
    // shared by characteristics and the request (lens, control, sensor...).
    Meta exifMeta(characteristics);
    const camera_metadata_t* settingsRaw = settings.getAndLock();
    if (settingsRaw == nullptr) {
        return fail("failed to lock request metadata for EXIF");
    }
    const size_t settingsEntries = get_camera_metadata_entry_count(settingsRaw);
    bool mergeOk = true;
    for (size_t i = 0; i < settingsEntries; ++i) {
        camera_metadata_ro_entry_t entry{};
        if (get_camera_metadata_ro_entry(settingsRaw, i, &entry) != 0 ||
            exifMeta.update(entry) != 0) {
            mergeOk = false;
            break;
        }
    }
    settings.unlock(settingsRaw);
    if (!mergeOk) {
        return fail("failed to merge request metadata for EXIF");
    }

    const int64_t exposureNs = controls.exposureTimeNs;
    const int32_t iso = controls.sensitivityIso;
    const int32_t orientation = request.jpegOrientation;
    const float aperture = profile.aperture;
    const float focalLength = profile.focalLengthMm;
    const uint8_t exifAwbMode = ANDROID_CONTROL_AWB_MODE_AUTO;
    if (exifMeta.update(ANDROID_SENSOR_EXPOSURE_TIME, &exposureNs, 1) != 0 ||
        exifMeta.update(ANDROID_SENSOR_SENSITIVITY, &iso, 1) != 0 ||
        exifMeta.update(ANDROID_JPEG_ORIENTATION, &orientation, 1) != 0 ||
        exifMeta.update(ANDROID_LENS_APERTURE, &aperture, 1) != 0 ||
        exifMeta.update(ANDROID_LENS_FOCAL_LENGTH, &focalLength, 1) != 0 ||
        exifMeta.update(ANDROID_CONTROL_AWB_MODE, &exifAwbMode, 1) != 0) {
        return fail("failed to update EXIF metadata");
    }

    std::unique_ptr<ExifUtils> exif(ExifUtils::create());
    if (!exif || !exif->initialize()) {
        return fail("failed to initialize EXIF writer");
    }
    if (!exif->setFromMetadata(exifMeta, width, height)) {
        return fail("failed to populate EXIF metadata");
    }
    if (!exif->setMake("Dell") || !exif->setModel("Latitude 7350 Detachable")) {
        return fail("failed to set EXIF make/model");
    }
    const uint32_t apertureMilli = static_cast<uint32_t>(profile.aperture * 100.0f + 0.5f);
    const uint32_t focalMilli = static_cast<uint32_t>(profile.focalLengthMm * 1000.0f + 0.5f);
    if (!exif->setAperture(apertureMilli, 100) || !exif->setFocalLength(focalMilli, 1000)) {
        return fail("failed to set EXIF aperture/focal length");
    }
    bool exifOk = exif->generateApp1(thumbJpeg.empty() ? nullptr : thumbJpeg.data(),
                                     static_cast<uint32_t>(thumbJpeg.size()));
    if (!exifOk && !thumbJpeg.empty()) {
        ALOGW("pvhk4.camera: thumbnail APP1 too large, encoding JPEG without thumbnail");
        exifOk = exif->generateApp1(nullptr, 0);
    }
    if (!exifOk) {
        return fail("failed to generate EXIF APP1");
    }

    const size_t jpegLimit = capacity - sizeof(CameraBlob);
    encoded_.resize(jpegLimit);
    size_t jpegSize = 0;
    if (!EncodeArgbToJpeg(argb_.data(), static_cast<int>(width), static_cast<int>(height),
                          request.jpegQuality, exif->getApp1Buffer(), exif->getApp1Length(),
                          encoded_.data(), encoded_.size(), &jpegSize, error)) {
        return false;
    }
    if (jpegSize == 0 || jpegSize > jpegLimit) {
        return fail("encoded JPEG does not fit the BLOB buffer");
    }
    jpegSize_ = jpegSize;
    return true;
}

bool JpegWriter::writeToBuffer(buffer_handle_t handle, uint64_t usage, size_t capacity,
                               int32_t* releaseFence, std::string* error) {
    if (releaseFence != nullptr) {
        *releaseFence = -1;
    }
    if (handle == nullptr) {
        if (error != nullptr) {
            *error = "null JPEG gralloc handle";
        }
        return false;
    }
    if (jpegSize_ == 0 || capacity != capacity_ || capacity < jpegSize_ + sizeof(CameraBlob)) {
        if (error != nullptr) {
            *error = "JPEG buffer capacity no longer matches prepared image";
        }
        return false;
    }
    void* base = importer_.lock(handle, usage, capacity);
    if (base == nullptr) {
        if (error != nullptr) {
            *error = "failed to lock JPEG BLOB buffer";
        }
        return false;
    }
    memcpy(base, encoded_.data(), jpegSize_);
    CameraBlob footer{};
    footer.blobId = CameraBlobId::JPEG;
    footer.blobSizeBytes = static_cast<int32_t>(jpegSize_);
    auto* footerDst = static_cast<uint8_t*>(base) + capacity - sizeof(CameraBlob);
    memcpy(footerDst, &footer, sizeof(CameraBlob));
    const int fence = importer_.unlock(handle);
    if (releaseFence != nullptr) {
        *releaseFence = fence;
    }
    return true;
}

}  // namespace pvhk4
