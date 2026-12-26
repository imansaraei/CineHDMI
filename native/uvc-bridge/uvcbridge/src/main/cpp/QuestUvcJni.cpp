#include <jni.h>

#include <memory>
#include <mutex>

#include "QuestVideoStreamer.h"
#include "QuestVulkanBridge.h"
#include "UsbAudioStreamer.h"
#include "clog.h"
#include "unity/IUnityInterface.h"

namespace {
std::mutex gStreamerMutex;
std::unique_ptr<quest_uvc::QuestVideoStreamer> gVideoStreamer;
std::unique_ptr<UsbAudioStreamer> gAudioStreamer;
} // namespace

extern "C" {

// ---- Unity Native Plugin Interface ----
void UNITY_INTERFACE_EXPORT UNITY_INTERFACE_API UnityPluginLoad(IUnityInterfaces* unityInterfaces) {
    quest_uvc::OnUnityPluginLoad(unityInterfaces);
}

void UNITY_INTERFACE_EXPORT UNITY_INTERFACE_API UnityPluginUnload() {
    quest_uvc::OnUnityPluginUnload();
}

// ---- Unity P/Invoke exports (libquestuvc) ----
UNITY_INTERFACE_EXPORT UnityRenderingEvent UNITY_INTERFACE_API QuestUvc_GetRenderEventFunc() {
    return quest_uvc::GetRenderEventFunc();
}

UNITY_INTERFACE_EXPORT void UNITY_INTERFACE_API QuestUvc_SetTargetTexture(void* nativeTexturePtr, int width, int height) {
    quest_uvc::SetTargetTexture(nativeTexturePtr, width, height);
}

UNITY_INTERFACE_EXPORT int UNITY_INTERFACE_API QuestUvc_IsVulkanReady() {
    return quest_uvc::IsVulkanReady() ? 1 : 0;
}

UNITY_INTERFACE_EXPORT int UNITY_INTERFACE_API QuestUvc_IsVulkanUploadActive() {
    return quest_uvc::IsVulkanUploadPathActive() ? 1 : 0;
}

UNITY_INTERFACE_EXPORT uint64_t UNITY_INTERFACE_API QuestUvc_GetUploadedFrameCount() {
    return quest_uvc::GetUploadedFrameCount();
}

UNITY_INTERFACE_EXPORT uint64_t UNITY_INTERFACE_API QuestUvc_GetCapturedFrameSequence() {
    return quest_uvc::GetCapturedFrameSequence();
}

UNITY_INTERFACE_EXPORT int UNITY_INTERFACE_API QuestUvc_GetVideoWidth() {
    return quest_uvc::GetCurrentBufferWidth();
}

UNITY_INTERFACE_EXPORT int UNITY_INTERFACE_API QuestUvc_GetVideoHeight() {
    return quest_uvc::GetCurrentBufferHeight();
}

UNITY_INTERFACE_EXPORT int UNITY_INTERFACE_API QuestUvc_CopyLatestFrame(
    void* dstPtr, int dstBytes, int* outWidth, int* outHeight, uint64_t* outSeq) {
    return quest_uvc::CopyLatestFrameToCpu(dstPtr, dstBytes, outWidth, outHeight, outSeq) ? 1 : 0;
}

// ---- JNI Lifecycle (intentionally does NOT call DestroyJavaVM) ----
JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM*, void*) {
    CLOGI("libquestuvc JNI_OnLoad OK");
    return JNI_VERSION_1_6;
}

// ---- JNI: Video ----
JNIEXPORT jint JNICALL Java_com_cinehdmi_uvc_QuestUvcNative_connectVideoNative(
    JNIEnv*, jclass, jint deviceFd, jint width, jint height, jint fps, jint libuvcFrameFormat) {
    std::lock_guard<std::mutex> lock(gStreamerMutex);
    gVideoStreamer = std::make_unique<quest_uvc::QuestVideoStreamer>(static_cast<intptr_t>(deviceFd));
    auto state = gVideoStreamer->Configure(
        width, height, fps, static_cast<uvc_frame_format>(libuvcFrameFormat));
    return static_cast<jint>(state);
}

JNIEXPORT jboolean JNICALL Java_com_cinehdmi_uvc_QuestUvcNative_startVideoNative(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gStreamerMutex);
    return (gVideoStreamer && gVideoStreamer->Start()) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_com_cinehdmi_uvc_QuestUvcNative_stopVideoNative(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gStreamerMutex);
    if (gVideoStreamer) {
        gVideoStreamer->Stop();
    }
}

JNIEXPORT void JNICALL Java_com_cinehdmi_uvc_QuestUvcNative_disconnectVideoNative(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gStreamerMutex);
    gVideoStreamer.reset();
    quest_uvc::ReleaseStagingBuffers();
}

JNIEXPORT jint JNICALL Java_com_cinehdmi_uvc_QuestUvcNative_getMeasuredVideoFpsNative(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gStreamerMutex);
    return gVideoStreamer ? gVideoStreamer->GetMeasuredFps() : 0;
}

JNIEXPORT jint JNICALL Java_com_cinehdmi_uvc_QuestUvcNative_getVideoWidthNative(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gStreamerMutex);
    return gVideoStreamer ? gVideoStreamer->GetWidth() : 0;
}

JNIEXPORT jint JNICALL Java_com_cinehdmi_uvc_QuestUvcNative_getVideoHeightNative(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gStreamerMutex);
    return gVideoStreamer ? gVideoStreamer->GetHeight() : 0;
}

JNIEXPORT jlong JNICALL Java_com_cinehdmi_uvc_QuestUvcNative_getCapturedFrameCountNative(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gStreamerMutex);
    return gVideoStreamer ? static_cast<jlong>(gVideoStreamer->GetCapturedFrameCount()) : 0L;
}

JNIEXPORT jint JNICALL Java_com_cinehdmi_uvc_QuestUvcNative_getLastVideoErrorCodeNative(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gStreamerMutex);
    return gVideoStreamer ? gVideoStreamer->GetLastErrorCode() : 0;
}

JNIEXPORT jint JNICALL Java_com_cinehdmi_uvc_QuestUvcNative_getUsbDeviceSpeedNative(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gStreamerMutex);
    if (gAudioStreamer) {
        return gAudioStreamer->getUsbDeviceSpeed();
    }
    return 0;
}

// ---- JNI: Audio ----
JNIEXPORT jboolean JNICALL Java_com_cinehdmi_uvc_QuestUvcNative_connectAudioNative(
    JNIEnv*, jclass,
    jint deviceFd,
    jint jAudioFormat,
    jint samplingFrequency,
    jint subFrameSize,
    jint channelCount,
    jint jAudioPerfMode,
    jint outputFramesPerBuffer) {
    std::lock_guard<std::mutex> lock(gStreamerMutex);
    gAudioStreamer = std::make_unique<UsbAudioStreamer>(
        static_cast<intptr_t>(deviceFd),
        static_cast<uint32_t>(jAudioFormat),
        static_cast<uint32_t>(samplingFrequency),
        static_cast<uint8_t>(subFrameSize),
        static_cast<uint8_t>(channelCount),
        static_cast<uint32_t>(jAudioPerfMode),
        static_cast<uint32_t>(outputFramesPerBuffer));
    return gAudioStreamer ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_com_cinehdmi_uvc_QuestUvcNative_startAudioNative(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gStreamerMutex);
    return (gAudioStreamer && gAudioStreamer->start()) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_com_cinehdmi_uvc_QuestUvcNative_stopAudioNative(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gStreamerMutex);
    if (gAudioStreamer) {
        gAudioStreamer->stop();
    }
}

JNIEXPORT void JNICALL Java_com_cinehdmi_uvc_QuestUvcNative_disconnectAudioNative(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gStreamerMutex);
    gAudioStreamer.reset();
}

JNIEXPORT void JNICALL Java_com_cinehdmi_uvc_QuestUvcNative_setAudioMutedNative(JNIEnv*, jclass, jboolean muted) {
    std::lock_guard<std::mutex> lock(gStreamerMutex);
    if (gAudioStreamer) {
        gAudioStreamer->setMuted(muted == JNI_TRUE);
    }
}

JNIEXPORT jint JNICALL Java_com_cinehdmi_uvc_QuestUvcNative_getMeasuredAudioRateNative(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lock(gStreamerMutex);
    return gAudioStreamer ? static_cast<jint>(gAudioStreamer->getMeasuredSamplingRate()) : 0;
}

} // extern "C"
