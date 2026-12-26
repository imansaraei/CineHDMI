#include "QuestVideoStreamer.h"

#include <android/imagedecoder.h>
#include <android/log.h>
#include <libyuv.h>
#include <libyuv/convert_argb.h>
#include <libyuv/planar_functions.h>
#include <sys/prctl.h>

#include <algorithm>
#include <cstring>

#include "QuestVulkanBridge.h"

#define SLOGI(...) __android_log_print(ANDROID_LOG_INFO, "QuestVideoStreamer", __VA_ARGS__)
#define SLOGW(...) __android_log_print(ANDROID_LOG_WARN, "QuestVideoStreamer", __VA_ARGS__)
#define SLOGE(...) __android_log_print(ANDROID_LOG_ERROR, "QuestVideoStreamer", __VA_ARGS__)

namespace quest_uvc {
namespace {

bool IsValidMjpegFrame(const uvc_frame_t* frame) {
    if (!frame || !frame->data || frame->data_bytes < 4) {
        return false;
    }
    const auto* bytes = static_cast<const uint8_t*>(frame->data);
    // Reject empty SOI+EOI frames
    if (frame->data_bytes == 4 && bytes[0] == 0xFF && bytes[1] == 0xD8 &&
        bytes[2] == 0xFF && bytes[3] == 0xD9) {
        return false;
    }
    return bytes[0] == 0xFF && bytes[1] == 0xD8 &&
           bytes[frame->data_bytes - 2] == 0xFF && bytes[frame->data_bytes - 1] == 0xD9;
}

} // namespace

QuestVideoStreamer::QuestVideoStreamer(intptr_t deviceFd) : deviceFd_(deviceFd) {
    if (libusb_set_option(nullptr, LIBUSB_OPTION_WEAK_AUTHORITY) != LIBUSB_SUCCESS) {
        SLOGE("libusb_set_option(LIBUSB_OPTION_WEAK_AUTHORITY) failed");
        state_ = VideoStreamerState::INIT_FAILED;
        return;
    }

    uvc_error_t res = uvc_init(&uvcContext_, nullptr);
    if (res != UVC_SUCCESS) {
        SLOGE("uvc_init failed: %s", uvc_strerror(res));
        lastErrorCode_.store(static_cast<int32_t>(res));
        state_ = VideoStreamerState::INIT_FAILED;
        return;
    }

    res = uvc_wrap(static_cast<int>(deviceFd), uvcContext_, &deviceHandle_);
    if (res != UVC_SUCCESS || !deviceHandle_) {
        SLOGE("uvc_wrap(fd=%ld) failed: %s", static_cast<long>(deviceFd), uvc_strerror(res));
        lastErrorCode_.store(static_cast<int32_t>(res));
        state_ = VideoStreamerState::INIT_FAILED;
        return;
    }

    state_ = VideoStreamerState::INITIALIZED;
    SLOGI("UVC device wrapped successfully (fd=%ld)", static_cast<long>(deviceFd));
}

QuestVideoStreamer::~QuestVideoStreamer() {
    Stop();
    if (deviceHandle_) {
        uvc_close(deviceHandle_);
        deviceHandle_ = nullptr;
    }
    if (uvcContext_) {
        uvc_exit(uvcContext_);
        uvcContext_ = nullptr;
    }
    SLOGI("QuestVideoStreamer destroyed");
}

void QuestVideoStreamer::LogAvailableFormats() const {
    if (!deviceHandle_) return;
    const uvc_format_desc_t* fmt = uvc_get_format_descs(deviceHandle_);
    SLOGI("--- UVC device formats ---");
    while (fmt) {
        const uvc_frame_desc_t* fr = fmt->frame_descs;
        while (fr) {
            const int32_t fps = fr->dwDefaultFrameInterval > 0 ? (10000000 / fr->dwDefaultFrameInterval) : 0;
            SLOGI("  %.4s %dx%d @%dfps", fmt->fourccFormat, fr->wWidth, fr->wHeight, fps);
            fr = fr->next;
        }
        fmt = fmt->next;
    }
}

VideoStreamerState QuestVideoStreamer::Configure(
    int32_t width,
    int32_t height,
    int32_t fps,
    uvc_frame_format format) {
    if (state_ == VideoStreamerState::INIT_FAILED || !deviceHandle_) {
        return VideoStreamerState::INIT_FAILED;
    }
    LogAvailableFormats();

    uvc_error_t res = uvc_get_stream_ctrl_format_size(
        deviceHandle_, &streamCtrl_, format, width, height, fps);
    if (res != UVC_SUCCESS) {
        SLOGE("uvc_get_stream_ctrl_format_size(fmt=%d %dx%d@%d) failed: %s",
              static_cast<int>(format), width, height, fps, uvc_strerror(res));
        lastErrorCode_.store(static_cast<int32_t>(res));
        state_ = VideoStreamerState::CONFIGURE_FAILED;
        return state_;
    }

    res = uvc_stream_open_ctrl(deviceHandle_, &streamHandle_, &streamCtrl_);
    if (res != UVC_SUCCESS || !streamHandle_) {
        SLOGE("uvc_stream_open_ctrl failed: %s", uvc_strerror(res));
        lastErrorCode_.store(static_cast<int32_t>(res));
        state_ = VideoStreamerState::CONFIGURE_FAILED;
        return state_;
    }

    captureWidth_ = width;
    captureHeight_ = height;
    captureFps_ = fps;
    captureFormat_ = format;

    if (!EnsureStagingBuffers(width, height)) {
        SLOGE("Failed to allocate staging buffers for %dx%d", width, height);
        state_ = VideoStreamerState::CONFIGURE_FAILED;
        return state_;
    }

    state_ = VideoStreamerState::CONFIGURED;
    SLOGI("Configured UVC stream: fmt=%d %dx%d @%dfps", static_cast<int>(format), width, height, fps);
    return state_;
}

bool QuestVideoStreamer::Start() {
    if (state_ != VideoStreamerState::CONFIGURED || !streamHandle_) {
        return false;
    }
    loggedFirstFrame_ = false;
    fpsCounter_ = 0;
    measuredFps_.store(0, std::memory_order_relaxed);
    rejectedFrames_.store(0, std::memory_order_relaxed);
    lastFrameSteadyNs_.store(0, std::memory_order_relaxed);
    fpsWindowStart_ = std::chrono::steady_clock::now();

    uvc_error_t res = uvc_stream_start(streamHandle_, CaptureFrameCallback, this, 0);
    if (res != UVC_SUCCESS) {
        SLOGE("uvc_stream_start failed: %d (%s)", res, uvc_strerror(res));
        lastErrorCode_.store(static_cast<int32_t>(res));
        state_ = VideoStreamerState::START_FAILED;
        return false;
    }
    state_ = VideoStreamerState::STARTED;
    SLOGI("UVC stream started");
    return true;
}

int32_t QuestVideoStreamer::GetMeasuredFps() const {
    const int64_t lastNs = lastFrameSteadyNs_.load(std::memory_order_relaxed);
    if (lastNs <= 0) {
        return 0;
    }
    const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    if (nowNs - lastNs > 1500000000LL) {
        return 0;
    }
    return measuredFps_.load(std::memory_order_relaxed);
}

bool QuestVideoStreamer::Stop() {
    if (!streamHandle_) {
        return true;
    }
    uvc_error_t res = uvc_stream_stop(streamHandle_);
    streamHandle_ = nullptr;
    if (res != UVC_SUCCESS) {
        SLOGW("uvc_stream_stop returned %d (%s)", res, uvc_strerror(res));
        state_ = VideoStreamerState::STOP_FAILED;
        return false;
    }
    state_ = VideoStreamerState::STOPPED;
    SLOGI("UVC stream stopped");
    return true;
}

void QuestVideoStreamer::CaptureFrameCallback(uvc_frame_t* frame, void* userData) {
    if (!frame || !frame->data || !userData) {
        return;
    }
    auto* self = static_cast<QuestVideoStreamer*>(userData);

    if (!self->loggedFirstFrame_) {
        prctl(PR_SET_NAME, "quest_uvc_cap");
        SLOGI("First UVC frame: fmt=%d bytes=%zu step=%zu %dx%d (configured %dx%d)",
              static_cast<int>(frame->frame_format),
              frame->data_bytes,
              frame->step,
              frame->width,
              frame->height,
              self->captureWidth_,
              self->captureHeight_);
        self->loggedFirstFrame_ = true;
    }

    const int w = self->captureWidth_;
    const int h = self->captureHeight_;
    if (frame->width != w || frame->height != h) {
        return;
    }

    // Strictly reject partial/oversized uncompressed payloads to prevent bottom-band corruption
    if (frame->frame_format == UVC_FRAME_FORMAT_NV12) {
        const size_t expected = static_cast<size_t>(w) * static_cast<size_t>(h) * 3u / 2u;
        if (frame->data_bytes != expected) {
            const uint64_t rej = self->rejectedFrames_.fetch_add(1, std::memory_order_relaxed) + 1;
            if (rej == 1 || (rej % 60) == 0) {
                SLOGW("Rejected NV12 frame: bytes=%zu expected=%zu (total=%llu)",
                      frame->data_bytes, expected, static_cast<unsigned long long>(rej));
            }
            return;
        }
    } else if (frame->frame_format == UVC_FRAME_FORMAT_YUYV ||
               frame->frame_format == UVC_FRAME_FORMAT_UYVY) {
        const size_t expected = static_cast<size_t>(w) * static_cast<size_t>(h) * 2u;
        if (frame->data_bytes != expected) {
            const uint64_t rej = self->rejectedFrames_.fetch_add(1, std::memory_order_relaxed) + 1;
            if (rej == 1 || (rej % 60) == 0) {
                SLOGW("Rejected YUYV/UYVY frame: bytes=%zu expected=%zu (total=%llu)",
                      frame->data_bytes, expected, static_cast<unsigned long long>(rej));
            }
            return;
        }
    } else if (frame->frame_format == UVC_FRAME_FORMAT_MJPEG) {
        if (!IsValidMjpegFrame(frame)) return;
    } else {
        return;
    }

    StagingSlotHandle slot = AcquireWriteSlot(w, h);
    if (slot.index < 0 || !slot.mappedPtr) {
        return;
    }

    uint8_t* dstRgba = slot.mappedPtr;
    const int dstStride = static_cast<int>(slot.rowStrideBytes);
    bool converted = false;

    if (frame->frame_format == UVC_FRAME_FORMAT_NV12) {
        // libyuv NV12ToABGR produces [R, G, B, A] bytes on little-endian ARM64 (matches VK_FORMAT_R8G8B8A8_UNORM).
        // Pass -h to flip vertically into Unity's bottom-left Texture2D origin (required for OVROverlay bypassBlit).
        const uint8_t* srcY = static_cast<const uint8_t*>(frame->data);
        const int srcStride = frame->step > 0 ? static_cast<int>(frame->step) : w;
        const uint8_t* srcUv = srcY + static_cast<size_t>(srcStride) * static_cast<size_t>(h);
        converted = (libyuv::NV12ToABGR(srcY, srcStride, srcUv, srcStride, dstRgba, dstStride, w, -h) == 0);
    } else if (frame->frame_format == UVC_FRAME_FORMAT_YUYV) {
        const uint8_t* srcYuy2 = static_cast<const uint8_t*>(frame->data);
        const int srcStride = frame->step > 0 ? static_cast<int>(frame->step) : w * 2;
        if (libyuv::YUY2ToARGB(srcYuy2, srcStride, dstRgba, dstStride, w, -h) == 0) {
            // Swap B and R in-place to convert [B,G,R,A] -> [R,G,B,A]
            libyuv::ABGRToARGB(dstRgba, dstStride, dstRgba, dstStride, w, h);
            converted = true;
        }
    } else if (frame->frame_format == UVC_FRAME_FORMAT_UYVY) {
        const uint8_t* srcUyvy = static_cast<const uint8_t*>(frame->data);
        const int srcStride = frame->step > 0 ? static_cast<int>(frame->step) : w * 2;
        if (libyuv::UYVYToARGB(srcUyvy, srcStride, dstRgba, dstStride, w, -h) == 0) {
            libyuv::ABGRToARGB(dstRgba, dstStride, dstRgba, dstStride, w, h);
            converted = true;
        }
    } else if (frame->frame_format == UVC_FRAME_FORMAT_MJPEG) {
        AImageDecoder* decoder = nullptr;
        int res = AImageDecoder_createFromBuffer(frame->data, frame->data_bytes, &decoder);
        if (res == ANDROID_IMAGE_DECODER_SUCCESS && decoder) {
            const AImageDecoderHeaderInfo* info = AImageDecoder_getHeaderInfo(decoder);
            if (AImageDecoderHeaderInfo_getWidth(info) == w &&
                AImageDecoderHeaderInfo_getHeight(info) == h) {
                AImageDecoder_setAndroidBitmapFormat(decoder, ANDROID_BITMAP_FORMAT_RGBA_8888);
                res = AImageDecoder_decodeImage(decoder, dstRgba, slot.rowStrideBytes, slot.sizeBytes);
                if (res == ANDROID_IMAGE_DECODER_SUCCESS) {
                    const size_t stride = slot.rowStrideBytes;
                    for (int y = 0; y < h / 2; ++y) {
                        uint8_t* topRow = dstRgba + static_cast<size_t>(y) * stride;
                        uint8_t* botRow = dstRgba + static_cast<size_t>(h - 1 - y) * stride;
                        std::swap_ranges(topRow, topRow + stride, botRow);
                    }
                    converted = true;
                }
            }
            AImageDecoder_delete(decoder);
        }
    }

    if (!converted) {
        return;
    }

    CommitWriteSlot(slot.index, w, h);
    self->capturedFrames_.fetch_add(1, std::memory_order_relaxed);

    const auto now = std::chrono::steady_clock::now();
    const int64_t nowNs = std::chrono::duration_cast<std::chrono::nanoseconds>(
        now.time_since_epoch()).count();
    self->lastFrameSteadyNs_.store(nowNs, std::memory_order_relaxed);

    self->fpsCounter_++;
    if (now - self->fpsWindowStart_ >= std::chrono::seconds(1)) {
        self->measuredFps_.store(self->fpsCounter_, std::memory_order_relaxed);
        self->fpsCounter_ = 0;
        self->fpsWindowStart_ = now;
    }
}

} // namespace quest_uvc
