#pragma once

#include <libusb/libusb.h>
#include <libuvc/libuvc.h>

#include <atomic>
#include <chrono>
#include <cstdint>

namespace quest_uvc {

enum class VideoStreamerState : int32_t {
    INITIAL = 0,
    INITIALIZED = 1,
    CONFIGURED = 2,
    STARTED = 3,
    STOPPED = 4,
    INIT_FAILED = 5,
    CONFIGURE_FAILED = 6,
    START_FAILED = 7,
    STOP_FAILED = 8,
};

class QuestVideoStreamer final {
public:
    static void CaptureFrameCallback(uvc_frame_t* frame, void* userData);

    explicit QuestVideoStreamer(intptr_t deviceFd);
    ~QuestVideoStreamer();

    VideoStreamerState Configure(int32_t width, int32_t height, int32_t fps, uvc_frame_format format);
    bool Start();
    bool Stop();

    VideoStreamerState GetState() const { return state_; }
    intptr_t GetDeviceFd() const { return deviceFd_; }
    int32_t GetWidth() const { return captureWidth_; }
    int32_t GetHeight() const { return captureHeight_; }
    int32_t GetMeasuredFps() const;
    uint64_t GetCapturedFrameCount() const { return capturedFrames_.load(std::memory_order_relaxed); }
    int32_t GetLastErrorCode() const { return lastErrorCode_.load(std::memory_order_relaxed); }

private:
    void LogAvailableFormats() const;

    uvc_context_t* uvcContext_ = nullptr;
    uvc_device_handle_t* deviceHandle_ = nullptr;
    uvc_stream_ctrl_t streamCtrl_{};
    uvc_stream_handle_t* streamHandle_ = nullptr;

    VideoStreamerState state_ = VideoStreamerState::INITIAL;
    intptr_t deviceFd_ = -1;

    int32_t captureWidth_ = 0;
    int32_t captureHeight_ = 0;
    int32_t captureFps_ = 0;
    uvc_frame_format captureFormat_ = UVC_FRAME_FORMAT_ANY;

    std::atomic<int32_t> measuredFps_{0};
    std::atomic<uint64_t> capturedFrames_{0};
    std::atomic<uint64_t> rejectedFrames_{0};
    std::atomic<int64_t> lastFrameSteadyNs_{0};
    std::atomic<int32_t> lastErrorCode_{0};

    std::chrono::steady_clock::time_point fpsWindowStart_{std::chrono::steady_clock::now()};
    int32_t fpsCounter_ = 0;
    bool loggedFirstFrame_ = false;
};

} // namespace quest_uvc
