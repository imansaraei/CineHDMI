#pragma once

#include <aaudio/AAudio.h>
#include <libusb/libusb.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "RingBuffer.h"

using namespace std::chrono;

enum class StreamerState : int {
    INITIAL,
    READY_TO_START,
    STARTING,
    STARTED,
    STOPPING,
    STOPPED,
    DESTROYING,
    DESTROYED,
    ERROR,
};

struct UsbAudioStreamerStats {
    uint32_t samplingFrequency = 0;
    uint32_t currentSamplingFrequency = 0;
    steady_clock::time_point t0_1_s{high_resolution_clock::now()};

    void recordSamples(uint32_t samples) {
        currentSamplingFrequency += samples;
        if (duration_cast<seconds>(high_resolution_clock::now() - t0_1_s) >= 1s) {
            t0_1_s = high_resolution_clock::now();
            samplingFrequency = currentSamplingFrequency;
            currentSamplingFrequency = 0;
        }
    }
};

class UsbAudioStreamer;

struct TransferUserData {
    TransferUserData(libusb_transfer* transfer_, UsbAudioStreamer* streamer_, bool isSubmitted_)
        : transfer(transfer_), streamer(streamer_), isSubmitted(isSubmitted_) {}
    libusb_transfer* transfer;
    UsbAudioStreamer* streamer;
    bool isSubmitted;

    ~TransferUserData() {
        libusb_free_transfer(transfer);
        streamer = nullptr;
    }
};

class UsbAudioStreamer final {
public:
    UsbAudioStreamer(const UsbAudioStreamer&) = delete;
    UsbAudioStreamer(UsbAudioStreamer&&) = delete;
    UsbAudioStreamer(
        intptr_t deviceFd,
        uint32_t jAudioFormat,
        uint32_t samplingFrequency,
        uint8_t subFrameSize,
        uint8_t channelCount,
        uint32_t jAudioPerfMode,
        uint32_t framesPerBurst);
    ~UsbAudioStreamer();

    UsbAudioStreamer& operator=(const UsbAudioStreamer&) = delete;
    UsbAudioStreamer& operator=(UsbAudioStreamer&&) = delete;

    libusb_context* context() { return context_; }
    int getUsbDeviceSpeed() const;
    uint32_t getMeasuredSamplingRate() const { return streamerStats_.samplingFrequency; }
    void setMuted(bool muted) { muted_.store(muted, std::memory_order_relaxed); }
    bool isMuted() const { return muted_.load(std::memory_order_relaxed); }

    bool start();
    bool stop();

private:
    uint32_t bytesInAudioFrames(int32_t numFrames) const {
        return static_cast<uint32_t>(numFrames) * channelCount_ * subFrameSize_;
    }
    uint32_t samplesFromByteCount(uint32_t bytes) const {
        return (channelCount_ > 0 && subFrameSize_ > 0) ? (bytes / channelCount_ / subFrameSize_) : 0;
    }
    bool hasActiveTransfers() const {
        return std::count_if(
            transfers_.begin(),
            transfers_.end(),
            [](const std::unique_ptr<TransferUserData>& t) { return t->isSubmitted; }) > 0;
    }

    bool resolveAudioInterface();
    bool startAudioPlayer();
    bool stopAudioPlayer();
    void allocateTransferRequests();
    bool submitTransferRequests();

    static aaudio_data_callback_result_t audioPlaybackCallback(
        AAudioStream* stream, void* userData, void* audioData, int32_t numFrames);
    static void transferCallback(libusb_transfer* transfer);

    libusb_context* context_ = nullptr;
    libusb_device_handle* deviceHandle_ = nullptr;
    libusb_config_descriptor* config_ = nullptr;
    std::vector<std::unique_ptr<TransferUserData>> transfers_{};
    uint8_t endpointAddress_ = 0;
    uint16_t maxPacketSize_ = 0;
    int detachedInterface_ = -1;
    int claimedInterface_ = -1;
    uint32_t jAudioFormat_ = 0;
    uint32_t samplingFrequency_ = 0;
    uint8_t subFrameSize_ = 0;
    uint8_t channelCount_ = 0;
    int32_t framesPerBurst_ = 0;
    int32_t bufferCapacityInFrames_ = 0;
    timeval libusbEventsTimeout_{.tv_sec = 0, .tv_usec = 100};
    std::unique_ptr<RingBufferPcm> ringBuffer_{std::make_unique<RingBufferPcm>(3072)};
    std::atomic<StreamerState> state_{StreamerState::INITIAL};
    std::atomic<bool> muted_{false};
    std::mutex mutex_;
    std::condition_variable stateChange_;
    volatile int stopUsbAudioCapture_{0};

    AAudioStreamBuilder* audioStreamBuilder_ = nullptr;
    AAudioStream* audioStream_ = nullptr;
    UsbAudioStreamerStats streamerStats_{};
    steady_clock::time_point callbackErrorLoggedAt_{seconds{0}};

    static constexpr uint32_t kIsochronousTransferTimeoutMillis = 500;
    static constexpr uint8_t kInterfaceSubClassStreaming = 0x02;
};
