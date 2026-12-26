#pragma once

#include <cstddef>
#include <cstdint>

#include "unity/IUnityGraphics.h"
#include "unity/IUnityInterface.h"

namespace quest_uvc {

struct StagingSlotHandle {
    int index = -1;
    uint8_t* mappedPtr = nullptr;
    int width = 0;
    int height = 0;
    size_t rowStrideBytes = 0;
    size_t sizeBytes = 0;
};

// Lifecycle (called by UnityPluginLoad / UnityPluginUnload)
void OnUnityPluginLoad(IUnityInterfaces* unityInterfaces);
void OnUnityPluginUnload();

// Vulkan staging pool management (thread-safe)
bool EnsureStagingBuffers(int width, int height);
void ReleaseStagingBuffers();
StagingSlotHandle AcquireWriteSlot(int width, int height);
void CommitWriteSlot(int slotIndex, int width, int height);

// Query & Unity C# interop
bool IsVulkanReady();
bool IsVulkanUploadPathActive();
uint64_t GetUploadedFrameCount();
uint64_t GetCapturedFrameSequence();
int GetCurrentBufferWidth();
int GetCurrentBufferHeight();
void SetTargetTexture(void* nativeTexturePtr, int width, int height);
UnityRenderingEvent GetRenderEventFunc();

// Fallback CPU copy path (used only if Vulkan bridge is unavailable)
bool CopyLatestFrameToCpu(void* dstPtr, int dstBytes, int* outWidth, int* outHeight, uint64_t* outSeq);

} // namespace quest_uvc
