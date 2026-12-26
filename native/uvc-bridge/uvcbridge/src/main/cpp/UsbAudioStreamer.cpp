/*
 * Adapted from facebookexperimental/usb-video (Apache 2.0).
 * Added atomic mute support so Unity can mute/unmute HDMI audio without restarting USB transfers.
 */
#include "UsbAudioStreamer.h"

#include <aaudio/AAudio.h>
#include <android/log.h>
#include <libusb/libusb.h>

#include <cstdlib>
#include <cstring>

#include "aaudio_type_conversion.h"

#define ALOGI(...) __android_log_print(ANDROID_LOG_INFO, "QuestAudioStreamer", __VA_ARGS__)
#define ALOGW(...) __android_log_print(ANDROID_LOG_WARN, "QuestAudioStreamer", __VA_ARGS__)
#define ALOGE(...) __android_log_print(ANDROID_LOG_ERROR, "QuestAudioStreamer", __VA_ARGS__)

UsbAudioStreamer::~UsbAudioStreamer() {
    if (audioStream_) {
        AAudioStream_close(audioStream_);
        audioStream_ = nullptr;
    }
    if (audioStreamBuilder_) {
        AAudioStreamBuilder_delete(audioStreamBuilder_);
        audioStreamBuilder_ = nullptr;
    }

    state_ = StreamerState::DESTROYING;

    if (deviceHandle_ && claimedInterface_ != -1) {
        libusb_release_interface(deviceHandle_, claimedInterface_);
    }
    if (deviceHandle_ && detachedInterface_ != -1) {
        libusb_attach_kernel_driver(deviceHandle_, detachedInterface_);
    }
    transfers_.clear();
    if (deviceHandle_) {
        libusb_close(deviceHandle_);
        deviceHandle_ = nullptr;
    }
    if (config_) {
        libusb_free_config_descriptor(config_);
        config_ = nullptr;
    }
    if (context_) {
        libusb_exit(context_);
        context_ = nullptr;
    }
    ringBuffer_.reset();
    state_ = StreamerState::DESTROYED;
    ALOGI("UsbAudioStreamer destroyed");
}

int UsbAudioStreamer::getUsbDeviceSpeed() const {
    if (!deviceHandle_) return LIBUSB_SPEED_UNKNOWN;
    libusb_device* dev = libusb_get_device(deviceHandle_);
    return dev ? libusb_get_device_speed(dev) : LIBUSB_SPEED_UNKNOWN;
}

bool UsbAudioStreamer::resolveAudioInterface() {
    if (!config_) return false;
    for (int i = 0; i < config_->bNumInterfaces; ++i) {
        const auto* iface = &config_->interface[i];
        for (int j = 0; j < iface->num_altsetting; ++j) {
            const auto* alt = &iface->altsetting[j];
            if (alt->bInterfaceClass == LIBUSB_CLASS_AUDIO &&
                alt->bInterfaceSubClass == kInterfaceSubClassStreaming &&
                alt->bNumEndpoints > 0) {
                for (int k = 0; k < alt->bNumEndpoints; ++k) {
                    const auto* ep = &alt->endpoint[k];
                    if ((ep->bEndpointAddress & LIBUSB_ENDPOINT_IN) != 0) {
                        const int ifaceNum = alt->bInterfaceNumber;
                        endpointAddress_ = ep->bEndpointAddress;
                        maxPacketSize_ = ep->wMaxPacketSize;
                        if (libusb_kernel_driver_active(deviceHandle_, ifaceNum) == 1) {
                            if (libusb_detach_kernel_driver(deviceHandle_, ifaceNum) != LIBUSB_SUCCESS) {
                                ALOGE("Failed to detach kernel driver on audio iface %d", ifaceNum);
                                return false;
                            }
                            detachedInterface_ = ifaceNum;
                        }
                        if (libusb_claim_interface(deviceHandle_, ifaceNum) != LIBUSB_SUCCESS) {
                            ALOGE("Failed to claim audio iface %d", ifaceNum);
                            return false;
                        }
                        claimedInterface_ = ifaceNum;
                        if (libusb_set_interface_alt_setting(deviceHandle_, ifaceNum, alt->bAlternateSetting) != LIBUSB_SUCCESS) {
                            ALOGE("Failed to set alt setting %d on audio iface %d", alt->bAlternateSetting, ifaceNum);
                            return false;
                        }
                        ALOGI("Claimed audio interface %d (ep=0x%02x maxPkt=%u)", ifaceNum, endpointAddress_, maxPacketSize_);
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

UsbAudioStreamer::UsbAudioStreamer(
    intptr_t deviceFd,
    uint32_t jAudioFormat,
    uint32_t samplingFrequency,
    uint8_t subFrameSize,
    uint8_t channelCount,
    uint32_t jAudioPerfMode,
    uint32_t framesPerBurst)
    : jAudioFormat_(jAudioFormat),
      samplingFrequency_(samplingFrequency),
      subFrameSize_(subFrameSize),
      channelCount_(channelCount),
      framesPerBurst_(static_cast<int32_t>(framesPerBurst)) {
    libusb_set_option(nullptr, LIBUSB_OPTION_WEAK_AUTHORITY);
    if (libusb_init(&context_) != LIBUSB_SUCCESS) {
        ALOGE("libusb_init failed for audio");
        state_ = StreamerState::ERROR;
        return;
    }
    libusb_set_option(context_, LIBUSB_OPTION_LOG_LEVEL, LIBUSB_LOG_LEVEL_ERROR);

    if (libusb_wrap_sys_device(context_, deviceFd, &deviceHandle_) != LIBUSB_SUCCESS || !deviceHandle_) {
        ALOGE("libusb_wrap_sys_device failed for audio");
        state_ = StreamerState::ERROR;
        return;
    }
    libusb_device* dev = libusb_get_device(deviceHandle_);
    if (libusb_get_active_config_descriptor(dev, &config_) != LIBUSB_SUCCESS || !config_) {
        ALOGE("libusb_get_active_config_descriptor failed for audio");
        state_ = StreamerState::ERROR;
        return;
    }

    if (AAudio_createStreamBuilder(&audioStreamBuilder_) != AAUDIO_OK || !audioStreamBuilder_) {
        state_ = StreamerState::ERROR;
        return;
    }
    AAudioStreamBuilder_setDirection(audioStreamBuilder_, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setFormat(audioStreamBuilder_, convertFormat(static_cast<int>(jAudioFormat_)));
    AAudioStreamBuilder_setSampleRate(audioStreamBuilder_, static_cast<int32_t>(samplingFrequency_));
    AAudioStreamBuilder_setChannelCount(audioStreamBuilder_, channelCount_);
    AAudioStreamBuilder_setPerformanceMode(audioStreamBuilder_, convertPerfMode(static_cast<int>(jAudioPerfMode)));
    AAudioStreamBuilder_setDataCallback(audioStreamBuilder_, audioPlaybackCallback, this);
    if (AAudioStreamBuilder_openStream(audioStreamBuilder_, &audioStream_) != AAUDIO_OK || !audioStream_) {
        ALOGE("AAudioStreamBuilder_openStream failed");
        state_ = StreamerState::ERROR;
        return;
    }

    if (!resolveAudioInterface()) {
        state_ = StreamerState::ERROR;
        return;
    }

    allocateTransferRequests();
    state_ = StreamerState::READY_TO_START;
}

void UsbAudioStreamer::allocateTransferRequests() {
    framesPerBurst_ = AAudioStream_getFramesPerBurst(audioStream_);
    bufferCapacityInFrames_ = AAudioStream_getBufferCapacityInFrames(audioStream_);
    const int32_t bytesPerBurst = framesPerBurst_ * subFrameSize_ * channelCount_;
    const int32_t numPackets = std::max(2, (bytesPerBurst + maxPacketSize_ - 1) / std::max<int32_t>(1, maxPacketSize_));
    const int32_t bufferSize = maxPacketSize_ * numPackets;
    const int32_t numTransfers = std::max(2, (bufferCapacityInFrames_ + framesPerBurst_ - 1) / std::max<int32_t>(1, framesPerBurst_));
    const size_t ringCap = static_cast<size_t>(bufferSize) * static_cast<size_t>(numTransfers) / std::max<size_t>(1, subFrameSize_);

    if (!ringBuffer_ || static_cast<size_t>(ringBuffer_->capacity()) != ringCap) {
        ringBuffer_ = std::make_unique<RingBufferPcm>(static_cast<int>(ringCap));
    }

    for (int32_t i = 0; i < numTransfers; ++i) {
        libusb_transfer* transfer = libusb_alloc_transfer(numPackets);
        if (!transfer) continue;
        transfers_.emplace_back(std::make_unique<TransferUserData>(transfer, this, false));
        auto* buf = static_cast<unsigned char*>(std::malloc(bufferSize));
        libusb_fill_iso_transfer(
            transfer,
            deviceHandle_,
            endpointAddress_,
            buf,
            bufferSize,
            numPackets,
            transferCallback,
            transfers_.back().get(),
            kIsochronousTransferTimeoutMillis);
        transfer->flags = LIBUSB_TRANSFER_SHORT_NOT_OK | LIBUSB_TRANSFER_FREE_BUFFER;
        libusb_set_iso_packet_lengths(transfer, maxPacketSize_);
    }
}

bool UsbAudioStreamer::submitTransferRequests() {
    int submitted = 0;
    for (const auto& td : transfers_) {
        if (libusb_submit_transfer(td->transfer) == LIBUSB_SUCCESS) {
            td->isSubmitted = true;
            submitted++;
        } else {
            td->isSubmitted = false;
        }
    }
    return submitted > 0;
}

bool UsbAudioStreamer::start() {
    if (state_ != StreamerState::READY_TO_START) return false;
    state_ = StreamerState::STARTING;
    stopUsbAudioCapture_ = 0;
    if (!submitTransferRequests() || !startAudioPlayer()) {
        state_ = StreamerState::ERROR;
        return false;
    }
    state_ = StreamerState::STARTED;
    ALOGI("Audio streaming started (%u Hz, %u ch)", samplingFrequency_, channelCount_);
    return true;
}

bool UsbAudioStreamer::stop() {
    if (state_ != StreamerState::STARTED && state_ != StreamerState::STARTING) {
        return true;
    }
    state_ = StreamerState::STOPPING;
    int tries = 0;
    while (hasActiveTransfers() && tries++ < 5) {
        std::unique_lock<std::mutex> lk(mutex_);
        stateChange_.wait_for(lk, 100ms);
    }
    stopUsbAudioCapture_ = 1;
    stopAudioPlayer();
    state_ = StreamerState::READY_TO_START;
    return true;
}

bool UsbAudioStreamer::startAudioPlayer() {
    if (!audioStream_ || AAudioStream_requestStart(audioStream_) != AAUDIO_OK) return false;
    aaudio_stream_state_t nextState = AAUDIO_STREAM_STATE_UNINITIALIZED;
    AAudioStream_waitForStateChange(audioStream_, AAUDIO_STREAM_STATE_STARTING, &nextState, 500LL * 1000000LL);
    return nextState == AAUDIO_STREAM_STATE_STARTED;
}

bool UsbAudioStreamer::stopAudioPlayer() {
    if (!audioStream_) return true;
    if (AAudioStream_requestStop(audioStream_) != AAUDIO_OK) return false;
    aaudio_stream_state_t nextState = AAUDIO_STREAM_STATE_UNINITIALIZED;
    AAudioStream_waitForStateChange(audioStream_, AAUDIO_STREAM_STATE_STOPPING, &nextState, 500LL * 1000000LL);
    return nextState == AAUDIO_STREAM_STATE_STOPPED;
}

aaudio_data_callback_result_t UsbAudioStreamer::audioPlaybackCallback(
    AAudioStream*, void* userData, void* audioData, int32_t numFrames) {
    auto* self = static_cast<UsbAudioStreamer*>(userData);
    const int32_t samplesToRead = static_cast<int32_t>(self->channelCount_) * numFrames;
    const uint32_t bytesToRead = self->bytesInAudioFrames(numFrames);

    libusb_handle_events_timeout_completed(
        self->context(),
        &self->libusbEventsTimeout_,
        const_cast<int*>(&self->stopUsbAudioCapture_));

    const size_t available = self->ringBuffer_->size();
    if (available < static_cast<size_t>(samplesToRead)) {
        std::memset(audioData, 0, bytesToRead);
    } else {
        self->ringBuffer_->read(static_cast<uint16_t*>(audioData), samplesToRead);
        if (self->muted_.load(std::memory_order_relaxed)) {
            std::memset(audioData, 0, bytesToRead);
        }
    }
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void UsbAudioStreamer::transferCallback(libusb_transfer* transfer) {
    if (!transfer || !transfer->user_data) return;
    auto* td = static_cast<TransferUserData*>(transfer->user_data);
    td->isSubmitted = false;
    if (transfer->status == LIBUSB_TRANSFER_NO_DEVICE) return;

    auto* self = td->streamer;
    const StreamerState state = self->state_.load();
    if (state == StreamerState::STOPPING) {
        if (!self->hasActiveTransfers()) {
            std::unique_lock<std::mutex> lk(self->mutex_);
            self->stateChange_.notify_one();
        }
        return;
    }
    if (state == StreamerState::DESTROYING || state == StreamerState::DESTROYED) return;

    int totalLen = 0;
    for (int i = 0; i < transfer->num_iso_packets; ++i) {
        const auto* pack = &transfer->iso_packet_desc[i];
        if (pack->status != LIBUSB_TRANSFER_COMPLETED) {
            const auto now = steady_clock::now();
            if (now - self->callbackErrorLoggedAt_ > 60s) {
                ALOGW("USB audio iso packet status %d (%s)", pack->status, libusb_error_name(pack->status));
                self->callbackErrorLoggedAt_ = now;
            }
            continue;
        }
        const uint8_t* data = libusb_get_iso_packet_buffer_simple(transfer, i);
        const int u16Count = pack->actual_length / 2;
        if (u16Count > 0) {
            self->ringBuffer_->write(reinterpret_cast<uint16_t*>(const_cast<uint8_t*>(data)), u16Count);
        }
        totalLen += pack->actual_length;
    }

    if (totalLen > 0) {
        self->streamerStats_.recordSamples(self->samplesFromByteCount(static_cast<uint32_t>(totalLen)));
    }

    if (totalLen > self->maxPacketSize_ * transfer->num_iso_packets) {
        return;
    }

    if (libusb_submit_transfer(transfer) == LIBUSB_SUCCESS) {
        td->isSubmitted = true;
    }
}
