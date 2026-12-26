#include "QuestVulkanBridge.h"

#include <android/log.h>
#include <vulkan/vulkan.h>

#include <array>
#include <atomic>
#include <cstring>
#include <limits>
#include <mutex>
#include <vector>

#include "unity/IUnityGraphicsVulkan.h"

#define VLOGI(...) __android_log_print(ANDROID_LOG_INFO, "QuestVulkanBridge", __VA_ARGS__)
#define VLOGW(...) __android_log_print(ANDROID_LOG_WARN, "QuestVulkanBridge", __VA_ARGS__)
#define VLOGE(...) __android_log_print(ANDROID_LOG_ERROR, "QuestVulkanBridge", __VA_ARGS__)

namespace quest_uvc {
namespace {

constexpr int kSlotCount = 3;
constexpr int kEventUploadFrame = 1;

struct StagingSlot {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint8_t* mappedPtr = nullptr;
    std::vector<uint8_t> cpuFallback;
    uint64_t lastUsedFrame = 0;
    uint64_t sequence = 0;
    bool isVulkanBacked = false;
};

struct VulkanFns {
    PFN_vkGetDeviceProcAddr getDeviceProcAddr = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties getPhysDevMemProps = nullptr;
    PFN_vkCreateBuffer createBuffer = nullptr;
    PFN_vkDestroyBuffer destroyBuffer = nullptr;
    PFN_vkGetBufferMemoryRequirements getBufferMemReqs = nullptr;
    PFN_vkAllocateMemory allocateMemory = nullptr;
    PFN_vkFreeMemory freeMemory = nullptr;
    PFN_vkBindBufferMemory bindBufferMemory = nullptr;
    PFN_vkMapMemory mapMemory = nullptr;
    PFN_vkUnmapMemory unmapMemory = nullptr;
    PFN_vkCmdCopyBufferToImage cmdCopyBufferToImage = nullptr;

    bool IsLoaded() const {
        return getPhysDevMemProps && createBuffer && destroyBuffer &&
               getBufferMemReqs && allocateMemory && freeMemory &&
               bindBufferMemory && mapMemory && unmapMemory && cmdCopyBufferToImage;
    }
};

struct PendingDestroy {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    uint64_t retireAfterFrame = 0;
};

IUnityGraphics* gGraphics = nullptr;
IUnityGraphicsVulkan* gVulkan = nullptr;
UnityVulkanInstance gVkInst{};
VulkanFns gFns{};

std::mutex gMutex;
std::array<StagingSlot, kSlotCount> gSlots{};
std::vector<PendingDestroy> gPendingDestroys;

int gBufferWidth = 0;
int gBufferHeight = 0;
size_t gBufferBytes = 0;

std::atomic<bool> gVulkanReady{false};
std::atomic<bool> gVulkanUploadActive{false};
std::atomic<int> gLatestReadySlot{-1};
std::atomic<int> gActiveWriteSlot{-1};
std::atomic<uint64_t> gFrameSequence{0};
std::atomic<uint64_t> gLastUploadedSequence{0};
std::atomic<uint64_t> gUploadedFrameCount{0};
std::atomic<uint64_t> gSafeFrameNumber{0};
std::atomic<uint64_t> gCurrentFrameNumber{0};

std::atomic<void*> gTargetTexturePtr{nullptr};
std::atomic<int> gTargetWidth{0};
std::atomic<int> gTargetHeight{0};
bool gEventConfigured = false;
bool gLoggedFormatMismatch = false;
bool gLoggedFirstCopy = false;

bool LoadVulkanFunctions(const UnityVulkanInstance& inst) {
    if (!inst.getInstanceProcAddr || inst.instance == VK_NULL_HANDLE || inst.device == VK_NULL_HANDLE) {
        return false;
    }
    gFns = VulkanFns{};
    gFns.getPhysDevMemProps = reinterpret_cast<PFN_vkGetPhysicalDeviceMemoryProperties>(
        inst.getInstanceProcAddr(inst.instance, "vkGetPhysicalDeviceMemoryProperties"));
    gFns.getDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        inst.getInstanceProcAddr(inst.instance, "vkGetDeviceProcAddr"));
    if (!gFns.getDeviceProcAddr) {
        VLOGE("Failed to load vkGetDeviceProcAddr");
        return false;
    }
    gFns.createBuffer = reinterpret_cast<PFN_vkCreateBuffer>(gFns.getDeviceProcAddr(inst.device, "vkCreateBuffer"));
    gFns.destroyBuffer = reinterpret_cast<PFN_vkDestroyBuffer>(gFns.getDeviceProcAddr(inst.device, "vkDestroyBuffer"));
    gFns.getBufferMemReqs = reinterpret_cast<PFN_vkGetBufferMemoryRequirements>(gFns.getDeviceProcAddr(inst.device, "vkGetBufferMemoryRequirements"));
    gFns.allocateMemory = reinterpret_cast<PFN_vkAllocateMemory>(gFns.getDeviceProcAddr(inst.device, "vkAllocateMemory"));
    gFns.freeMemory = reinterpret_cast<PFN_vkFreeMemory>(gFns.getDeviceProcAddr(inst.device, "vkFreeMemory"));
    gFns.bindBufferMemory = reinterpret_cast<PFN_vkBindBufferMemory>(gFns.getDeviceProcAddr(inst.device, "vkBindBufferMemory"));
    gFns.mapMemory = reinterpret_cast<PFN_vkMapMemory>(gFns.getDeviceProcAddr(inst.device, "vkMapMemory"));
    gFns.unmapMemory = reinterpret_cast<PFN_vkUnmapMemory>(gFns.getDeviceProcAddr(inst.device, "vkUnmapMemory"));
    gFns.cmdCopyBufferToImage = reinterpret_cast<PFN_vkCmdCopyBufferToImage>(gFns.getDeviceProcAddr(inst.device, "vkCmdCopyBufferToImage"));
    return gFns.IsLoaded();
}

int32_t FindMemoryType(uint32_t typeBits, VkMemoryPropertyFlags requiredFlags) {
    VkPhysicalDeviceMemoryProperties memProps{};
    gFns.getPhysDevMemProps(gVkInst.physicalDevice, &memProps);
    for (uint32_t i = 0; i < memProps.memoryTypeCount; ++i) {
        if ((typeBits & (1u << i)) && ((memProps.memoryTypes[i].propertyFlags & requiredFlags) == requiredFlags)) {
            return static_cast<int32_t>(i);
        }
    }
    return -1;
}

void RetireOldBuffersLocked(uint64_t safeFrame, bool forceAll) {
    if (!gFns.destroyBuffer || !gFns.freeMemory || gVkInst.device == VK_NULL_HANDLE) {
        gPendingDestroys.clear();
        return;
    }
    auto it = gPendingDestroys.begin();
    while (it != gPendingDestroys.end()) {
        if (forceAll || it->retireAfterFrame <= safeFrame) {
            if (it->buffer != VK_NULL_HANDLE) {
                gFns.destroyBuffer(gVkInst.device, it->buffer, nullptr);
            }
            if (it->memory != VK_NULL_HANDLE) {
                gFns.freeMemory(gVkInst.device, it->memory, nullptr);
            }
            it = gPendingDestroys.erase(it);
        } else {
            ++it;
        }
    }
}

void ClearSlotsLocked(bool deferVulkanDestroy) {
    const uint64_t currentFrame = gCurrentFrameNumber.load(std::memory_order_relaxed);
    for (auto& slot : gSlots) {
        if (slot.isVulkanBacked && slot.buffer != VK_NULL_HANDLE) {
            if (slot.mappedPtr && gFns.unmapMemory && gVkInst.device != VK_NULL_HANDLE) {
                gFns.unmapMemory(gVkInst.device, slot.memory);
            }
            if (deferVulkanDestroy) {
                gPendingDestroys.push_back(PendingDestroy{slot.buffer, slot.memory, currentFrame + 4});
            } else if (gFns.destroyBuffer && gFns.freeMemory && gVkInst.device != VK_NULL_HANDLE) {
                gFns.destroyBuffer(gVkInst.device, slot.buffer, nullptr);
                gFns.freeMemory(gVkInst.device, slot.memory, nullptr);
            }
        }
        slot.buffer = VK_NULL_HANDLE;
        slot.memory = VK_NULL_HANDLE;
        slot.mappedPtr = nullptr;
        slot.cpuFallback.clear();
        slot.lastUsedFrame = 0;
        slot.sequence = 0;
        slot.isVulkanBacked = false;
    }
    gLatestReadySlot.store(-1, std::memory_order_release);
    gActiveWriteSlot.store(-1, std::memory_order_release);
    gBufferWidth = 0;
    gBufferHeight = 0;
    gBufferBytes = 0;
    gLoggedFirstCopy = false;
    gLoggedFormatMismatch = false;
}

void InitVulkanState() {
    if (!gGraphics || !gVulkan) {
        return;
    }
    if (gGraphics->GetRenderer() != kUnityGfxRendererVulkan) {
        VLOGW("Active renderer is not Vulkan (%d); CPU fallback will be used.", gGraphics->GetRenderer());
        gVulkanReady.store(false, std::memory_order_release);
        return;
    }
    gVkInst = gVulkan->Instance();
    if (!LoadVulkanFunctions(gVkInst)) {
        VLOGE("Failed to load required Vulkan device functions");
        gVulkanReady.store(false, std::memory_order_release);
        return;
    }
    if (!gEventConfigured) {
        UnityVulkanPluginEventConfig cfg{};
        cfg.renderPassPrecondition = kUnityVulkanRenderPass_EnsureOutside;
        cfg.graphicsQueueAccess = kUnityVulkanGraphicsQueueAccess_DontCare;
        cfg.flags = kUnityVulkanEventConfigFlag_EnsurePreviousFrameSubmission;
        gVulkan->ConfigureEvent(kEventUploadFrame, &cfg);
        gEventConfigured = true;
    }
    gVulkanReady.store(true, std::memory_order_release);
    VLOGI("Vulkan bridge initialized (device=%p, queue=%p)", gVkInst.device, gVkInst.graphicsQueue);
}

void UNITY_INTERFACE_API OnGraphicsDeviceEvent(UnityGfxDeviceEventType eventType) {
    if (eventType == kUnityGfxDeviceEventInitialize) {
        InitVulkanState();
    } else if (eventType == kUnityGfxDeviceEventShutdown) {
        std::lock_guard<std::mutex> lock(gMutex);
        gVulkanReady.store(false, std::memory_order_release);
        gVulkanUploadActive.store(false, std::memory_order_release);
        ClearSlotsLocked(false);
        RetireOldBuffersLocked(0, true);
        gVkInst = UnityVulkanInstance{};
        gFns = VulkanFns{};
        gEventConfigured = false;
        VLOGI("Vulkan bridge shut down");
    }
}

void UNITY_INTERFACE_API OnRenderEvent(int eventId) {
    if (eventId != kEventUploadFrame) {
        return;
    }
    if (!gVulkanReady.load(std::memory_order_acquire) || !gVulkan) {
        return;
    }

    UnityVulkanRecordingState recState{};
    if (!gVulkan->CommandRecordingState(&recState, kUnityVulkanGraphicsQueueAccess_DontCare)) {
        return;
    }
    gCurrentFrameNumber.store(recState.currentFrameNumber, std::memory_order_relaxed);
    gSafeFrameNumber.store(recState.safeFrameNumber, std::memory_order_relaxed);

    {
        std::lock_guard<std::mutex> lock(gMutex);
        RetireOldBuffersLocked(recState.safeFrameNumber, false);
    }

    const uint64_t seq = gFrameSequence.load(std::memory_order_acquire);
    if (seq == 0 || seq == gLastUploadedSequence.load(std::memory_order_relaxed)) {
        return;
    }

    void* texPtr = gTargetTexturePtr.load(std::memory_order_acquire);
    const int dstW = gTargetWidth.load(std::memory_order_relaxed);
    const int dstH = gTargetHeight.load(std::memory_order_relaxed);
    if (!texPtr || dstW <= 0 || dstH <= 0) {
        return;
    }

    std::lock_guard<std::mutex> lock(gMutex);
    const int readyIdx = gLatestReadySlot.load(std::memory_order_acquire);
    if (readyIdx < 0 || readyIdx >= kSlotCount) {
        return;
    }
    if (gBufferWidth != dstW || gBufferHeight != dstH) {
        return;
    }
    StagingSlot& slot = gSlots[readyIdx];
    if (!slot.isVulkanBacked || slot.buffer == VK_NULL_HANDLE) {
        gVulkanUploadActive.store(false, std::memory_order_release);
        return;
    }

    UnityVulkanImage dstImage{};
    const bool accessed = gVulkan->AccessTexture(
        texPtr,
        UnityVulkanWholeImage,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_ACCESS_TRANSFER_WRITE_BIT,
        kUnityVulkanResourceAccess_PipelineBarrier,
        &dstImage);

    if (!accessed || dstImage.image == VK_NULL_HANDLE) {
        if (!gLoggedFormatMismatch) {
            VLOGW("AccessTexture failed for target texture %p", texPtr);
            gLoggedFormatMismatch = true;
        }
        return;
    }
    if (dstImage.extent.width != static_cast<uint32_t>(dstW) ||
        dstImage.extent.height != static_cast<uint32_t>(dstH)) {
        if (!gLoggedFormatMismatch) {
            VLOGW("Texture extent mismatch: dst=%ux%u, src=%dx%d",
                  dstImage.extent.width, dstImage.extent.height, dstW, dstH);
            gLoggedFormatMismatch = true;
        }
        return;
    }
    if ((dstImage.usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) == 0) {
        if (!gLoggedFormatMismatch) {
            VLOGE("Target texture lacks VK_IMAGE_USAGE_TRANSFER_DST_BIT (usage=0x%x)", dstImage.usage);
            gLoggedFormatMismatch = true;
        }
        gVulkanUploadActive.store(false, std::memory_order_release);
        return;
    }

    // Re-fetch recording state after AccessTexture (header notes resource access invalidates prior recState)
    if (!gVulkan->CommandRecordingState(&recState, kUnityVulkanGraphicsQueueAccess_DontCare) ||
        recState.commandBuffer == VK_NULL_HANDLE) {
        return;
    }

    VkBufferImageCopy region{};
    region.bufferOffset = 0;
    region.bufferRowLength = 0;
    region.bufferImageHeight = 0;
    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.mipLevel = 0;
    region.imageSubresource.baseArrayLayer = 0;
    region.imageSubresource.layerCount = 1;
    region.imageOffset = {0, 0, 0};
    region.imageExtent = {static_cast<uint32_t>(dstW), static_cast<uint32_t>(dstH), 1};

    gFns.cmdCopyBufferToImage(
        recState.commandBuffer,
        slot.buffer,
        dstImage.image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1,
        &region);

    slot.lastUsedFrame = recState.currentFrameNumber;
    gLastUploadedSequence.store(seq, std::memory_order_relaxed);
    gUploadedFrameCount.fetch_add(1, std::memory_order_relaxed);
    gVulkanUploadActive.store(true, std::memory_order_release);

    if (!gLoggedFirstCopy) {
        VLOGI("First Vulkan zero-extra-copy upload succeeded (%dx%d, format=%d, usage=0x%x)",
              dstW, dstH, static_cast<int>(dstImage.format), dstImage.usage);
        gLoggedFirstCopy = true;
    }
}

bool AllocateVulkanSlot(StagingSlot& slot, size_t sizeBytes) {
    VkBufferCreateInfo bufInfo{};
    bufInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bufInfo.size = sizeBytes;
    bufInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bufInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    if (gFns.createBuffer(gVkInst.device, &bufInfo, nullptr, &slot.buffer) != VK_SUCCESS) {
        VLOGE("vkCreateBuffer failed (%zu bytes)", sizeBytes);
        return false;
    }

    VkMemoryRequirements memReqs{};
    gFns.getBufferMemReqs(gVkInst.device, slot.buffer, &memReqs);

    int32_t memType = FindMemoryType(
        memReqs.memoryTypeBits,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (memType < 0) {
        memType = FindMemoryType(memReqs.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);
    }
    if (memType < 0) {
        VLOGE("No HOST_VISIBLE Vulkan memory type available for staging buffer");
        gFns.destroyBuffer(gVkInst.device, slot.buffer, nullptr);
        slot.buffer = VK_NULL_HANDLE;
        return false;
    }

    VkMemoryAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocInfo.allocationSize = memReqs.size;
    allocInfo.memoryTypeIndex = static_cast<uint32_t>(memType);

    if (gFns.allocateMemory(gVkInst.device, &allocInfo, nullptr, &slot.memory) != VK_SUCCESS) {
        VLOGE("vkAllocateMemory failed (%llu bytes)", static_cast<unsigned long long>(memReqs.size));
        gFns.destroyBuffer(gVkInst.device, slot.buffer, nullptr);
        slot.buffer = VK_NULL_HANDLE;
        return false;
    }

    if (gFns.bindBufferMemory(gVkInst.device, slot.buffer, slot.memory, 0) != VK_SUCCESS) {
        VLOGE("vkBindBufferMemory failed");
        gFns.freeMemory(gVkInst.device, slot.memory, nullptr);
        gFns.destroyBuffer(gVkInst.device, slot.buffer, nullptr);
        slot.buffer = VK_NULL_HANDLE;
        slot.memory = VK_NULL_HANDLE;
        return false;
    }

    void* mapped = nullptr;
    if (gFns.mapMemory(gVkInst.device, slot.memory, 0, memReqs.size, 0, &mapped) != VK_SUCCESS || !mapped) {
        VLOGE("vkMapMemory failed");
        gFns.freeMemory(gVkInst.device, slot.memory, nullptr);
        gFns.destroyBuffer(gVkInst.device, slot.buffer, nullptr);
        slot.buffer = VK_NULL_HANDLE;
        slot.memory = VK_NULL_HANDLE;
        return false;
    }

    slot.mappedPtr = static_cast<uint8_t*>(mapped);
    slot.isVulkanBacked = true;
    std::memset(slot.mappedPtr, 0, sizeBytes);
    return true;
}

} // namespace

void OnUnityPluginLoad(IUnityInterfaces* unityInterfaces) {
    if (!unityInterfaces) {
        return;
    }
    gGraphics = unityInterfaces->Get<IUnityGraphics>();
    gVulkan = unityInterfaces->Get<IUnityGraphicsVulkan>();
    if (gGraphics) {
        gGraphics->RegisterDeviceEventCallback(OnGraphicsDeviceEvent);
        if (gGraphics->GetRenderer() == kUnityGfxRendererVulkan) {
            InitVulkanState();
        }
    }
    VLOGI("UnityPluginLoad complete (vulkanReady=%d)", gVulkanReady.load() ? 1 : 0);
}

void OnUnityPluginUnload() {
    if (gGraphics) {
        gGraphics->UnregisterDeviceEventCallback(OnGraphicsDeviceEvent);
    }
    std::lock_guard<std::mutex> lock(gMutex);
    gVulkanReady.store(false, std::memory_order_release);
    gVulkanUploadActive.store(false, std::memory_order_release);
    ClearSlotsLocked(false);
    RetireOldBuffersLocked(0, true);
    gGraphics = nullptr;
    gVulkan = nullptr;
}

bool EnsureStagingBuffers(int width, int height) {
    if (width <= 0 || height <= 0) {
        return false;
    }
    std::lock_guard<std::mutex> lock(gMutex);
    const size_t needed = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    if (gBufferWidth == width && gBufferHeight == height && gBufferBytes == needed) {
        const bool allReady = gSlots[0].mappedPtr != nullptr;
        if (allReady) {
            return true;
        }
    }

    ClearSlotsLocked(gVulkanReady.load(std::memory_order_acquire));

    const bool useVulkan = gVulkanReady.load(std::memory_order_acquire);
    bool vkOk = useVulkan;
    for (int i = 0; i < kSlotCount; ++i) {
        if (vkOk) {
            vkOk = AllocateVulkanSlot(gSlots[i], needed);
            if (!vkOk) {
                VLOGW("Falling back to CPU staging buffers");
                ClearSlotsLocked(false);
                break;
            }
        }
    }

    if (!vkOk) {
        for (int i = 0; i < kSlotCount; ++i) {
            gSlots[i].cpuFallback.assign(needed, 0);
            gSlots[i].mappedPtr = gSlots[i].cpuFallback.data();
            gSlots[i].isVulkanBacked = false;
        }
        gVulkanUploadActive.store(false, std::memory_order_release);
    }

    gBufferWidth = width;
    gBufferHeight = height;
    gBufferBytes = needed;
    VLOGI("Allocated %d staging buffers (%dx%d, %.2f MB each, mode=%s)",
          kSlotCount, width, height, static_cast<double>(needed) / (1024.0 * 1024.0),
          vkOk ? "Vulkan Zero-Copy" : "CPU Fallback");
    return true;
}

void ReleaseStagingBuffers() {
    std::lock_guard<std::mutex> lock(gMutex);
    ClearSlotsLocked(gVulkanReady.load(std::memory_order_acquire));
}

StagingSlotHandle AcquireWriteSlot(int width, int height) {
    StagingSlotHandle handle{};
    std::lock_guard<std::mutex> lock(gMutex);
    if (gBufferWidth != width || gBufferHeight != height || !gSlots[0].mappedPtr) {
        return handle;
    }

    const int readyIdx = gLatestReadySlot.load(std::memory_order_acquire);
    const uint64_t safeFrame = gSafeFrameNumber.load(std::memory_order_relaxed);

    int chosen = -1;
    uint64_t oldestFrame = std::numeric_limits<uint64_t>::max();
    for (int i = 0; i < kSlotCount; ++i) {
        if (i == readyIdx) {
            continue;
        }
        if (gSlots[i].lastUsedFrame <= safeFrame) {
            chosen = i;
            break;
        }
        if (gSlots[i].lastUsedFrame < oldestFrame) {
            oldestFrame = gSlots[i].lastUsedFrame;
            chosen = i;
        }
    }
    if (chosen < 0) {
        chosen = 0;
    }

    gActiveWriteSlot.store(chosen, std::memory_order_release);
    handle.index = chosen;
    handle.mappedPtr = gSlots[chosen].mappedPtr;
    handle.width = gBufferWidth;
    handle.height = gBufferHeight;
    handle.rowStrideBytes = static_cast<size_t>(gBufferWidth) * 4u;
    handle.sizeBytes = gBufferBytes;
    return handle;
}

void CommitWriteSlot(int slotIndex, int width, int height) {
    if (slotIndex < 0 || slotIndex >= kSlotCount) {
        return;
    }
    std::lock_guard<std::mutex> lock(gMutex);
    if (gBufferWidth != width || gBufferHeight != height) {
        return;
    }
    const uint64_t nextSeq = gFrameSequence.load(std::memory_order_relaxed) + 1;
    gSlots[slotIndex].sequence = nextSeq;
    gLatestReadySlot.store(slotIndex, std::memory_order_release);
    gFrameSequence.store(nextSeq, std::memory_order_release);
    gActiveWriteSlot.store(-1, std::memory_order_release);
}

bool IsVulkanReady() {
    return gVulkanReady.load(std::memory_order_acquire);
}

bool IsVulkanUploadPathActive() {
    return gVulkanUploadActive.load(std::memory_order_acquire);
}

uint64_t GetUploadedFrameCount() {
    return gUploadedFrameCount.load(std::memory_order_relaxed);
}

uint64_t GetCapturedFrameSequence() {
    return gFrameSequence.load(std::memory_order_acquire);
}

int GetCurrentBufferWidth() {
    std::lock_guard<std::mutex> lock(gMutex);
    return gBufferWidth;
}

int GetCurrentBufferHeight() {
    std::lock_guard<std::mutex> lock(gMutex);
    return gBufferHeight;
}

void SetTargetTexture(void* nativeTexturePtr, int width, int height) {
    gTargetWidth.store(width, std::memory_order_relaxed);
    gTargetHeight.store(height, std::memory_order_relaxed);
    gTargetTexturePtr.store(nativeTexturePtr, std::memory_order_release);
    gLoggedFirstCopy = false;
    gLoggedFormatMismatch = false;
    VLOGI("SetTargetTexture ptr=%p (%dx%d)", nativeTexturePtr, width, height);
}

UnityRenderingEvent GetRenderEventFunc() {
    return OnRenderEvent;
}

bool CopyLatestFrameToCpu(void* dstPtr, int dstBytes, int* outWidth, int* outHeight, uint64_t* outSeq) {
    if (!dstPtr || dstBytes <= 0) {
        return false;
    }
    std::lock_guard<std::mutex> lock(gMutex);
    const int readyIdx = gLatestReadySlot.load(std::memory_order_acquire);
    if (readyIdx < 0 || readyIdx >= kSlotCount || !gSlots[readyIdx].mappedPtr) {
        return false;
    }
    if (static_cast<size_t>(dstBytes) < gBufferBytes || gBufferBytes == 0) {
        return false;
    }
    const uint64_t seq = gSlots[readyIdx].sequence;
    if (outSeq && *outSeq == seq) {
        return false;
    }
    std::memcpy(dstPtr, gSlots[readyIdx].mappedPtr, gBufferBytes);
    if (outWidth) *outWidth = gBufferWidth;
    if (outHeight) *outHeight = gBufferHeight;
    if (outSeq) *outSeq = seq;
    return true;
}

} // namespace quest_uvc
