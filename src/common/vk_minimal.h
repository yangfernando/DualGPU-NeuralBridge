#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <cstdint>

// ============================================================================
// Minimal zero-SDK Vulkan 1.0 - 1.3 + KHR Win32 Interop C ABI Header (x64)
// Used by xproc_vk_layer.dll without requiring the external Vulkan SDK.
// ============================================================================

#define VKAPI_ATTR
#define VKAPI_CALL __stdcall
#define VKAPI_PTR  __stdcall

#define VK_NULL_HANDLE 0
#define VK_TRUE  1u
#define VK_FALSE 0u
#define VK_WHOLE_SIZE (~0ULL)
#define VK_QUEUE_FAMILY_IGNORED (~0U)
#define VK_MAX_PHYSICAL_DEVICE_NAME_SIZE 256
#define VK_MAX_EXTENSION_NAME_SIZE 256
#define VK_UUID_SIZE 16
#define VK_LUID_SIZE 8
#define VK_MAX_MEMORY_TYPES 32
#define VK_MAX_MEMORY_HEAPS 16
#define VK_MAX_DEVICE_GROUP_SIZE 32
#define VK_API_VERSION_1_1 ((0U << 29) | (1U << 22) | (1U << 12) | 0U)

typedef uint32_t VkBool32;
typedef uint32_t VkFlags;
typedef uint64_t VkFlags64;
typedef uint64_t VkDeviceSize;

// Dispatchable handles (first 8 bytes at handle target are loader dispatch pointer)
#define VK_DEFINE_HANDLE(object) typedef struct object##_T* object;
// Non-dispatchable handles (64-bit integer handles on Win64)
#define VK_DEFINE_NON_DISPATCHABLE_HANDLE(object) typedef uint64_t object;

VK_DEFINE_HANDLE(VkInstance)
VK_DEFINE_HANDLE(VkPhysicalDevice)
VK_DEFINE_HANDLE(VkDevice)
VK_DEFINE_HANDLE(VkQueue)
VK_DEFINE_HANDLE(VkCommandBuffer)

VK_DEFINE_NON_DISPATCHABLE_HANDLE(VkSemaphore)
VK_DEFINE_NON_DISPATCHABLE_HANDLE(VkFence)
VK_DEFINE_NON_DISPATCHABLE_HANDLE(VkDeviceMemory)
VK_DEFINE_NON_DISPATCHABLE_HANDLE(VkBuffer)
VK_DEFINE_NON_DISPATCHABLE_HANDLE(VkImage)
VK_DEFINE_NON_DISPATCHABLE_HANDLE(VkImageView)
VK_DEFINE_NON_DISPATCHABLE_HANDLE(VkCommandPool)
VK_DEFINE_NON_DISPATCHABLE_HANDLE(VkSurfaceKHR)
VK_DEFINE_NON_DISPATCHABLE_HANDLE(VkSwapchainKHR)

typedef void (VKAPI_PTR *PFN_vkVoidFunction)(void);

typedef enum VkResult {
    VK_SUCCESS = 0,
    VK_NOT_READY = 1,
    VK_TIMEOUT = 2,
    VK_INCOMPLETE = 5,
    VK_ERROR_OUT_OF_HOST_MEMORY = -1,
    VK_ERROR_OUT_OF_DEVICE_MEMORY = -2,
    VK_ERROR_INITIALIZATION_FAILED = -3,
    VK_ERROR_DEVICE_LOST = -4,
    VK_ERROR_EXTENSION_NOT_PRESENT = -7,
    VK_ERROR_FEATURE_NOT_PRESENT = -8,
    VK_SUBOPTIMAL_KHR = 1000001003,
    VK_ERROR_OUT_OF_DATE_KHR = -1000001004
} VkResult;

typedef enum VkStructureType {
    VK_STRUCTURE_TYPE_APPLICATION_INFO = 0,
    VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO = 1,
    VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO = 2,
    VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO = 3,
    VK_STRUCTURE_TYPE_SUBMIT_INFO = 4,
    VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO = 5,
    VK_STRUCTURE_TYPE_FENCE_CREATE_INFO = 8,
    VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO = 9,
    VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO = 12,
    VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO = 39,
    VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO = 40,
    VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO = 42,
    VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER = 45,
    VK_STRUCTURE_TYPE_LOADER_INSTANCE_CREATE_INFO = 47,
    VK_STRUCTURE_TYPE_LOADER_DEVICE_CREATE_INFO = 48,
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES = 51,
    VK_STRUCTURE_TYPE_DEVICE_QUEUE_INFO_2 = 1000145003,
    VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR = 1000001000,
    VK_STRUCTURE_TYPE_PRESENT_INFO_KHR = 1000001001,
    VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR = 1000009000,
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2 = 1000059001,
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_GROUP_PROPERTIES = 1000070000,
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES = 1000071004,
    VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_BUFFER_CREATE_INFO = 1000072000,
    VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR = 1000073000,
    VK_STRUCTURE_TYPE_MEMORY_WIN32_HANDLE_PROPERTIES_KHR = 1000073002,
    VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_WIN32_HANDLE_INFO_KHR = 1000078000,
    VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO = 1000127001,
    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES = 1000207000,
    VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO = 1000207002,
    VK_STRUCTURE_TYPE_TIMELINE_SEMAPHORE_SUBMIT_INFO = 1000207003,
    VK_STRUCTURE_TYPE_SUBMIT_INFO_2 = 1000314004,
    VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO = 1000314005,
    VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO = 1000314006
} VkStructureType;

typedef struct VkBaseInStructure {
    VkStructureType sType;
    const struct VkBaseInStructure* pNext;
} VkBaseInStructure;

typedef struct VkBaseOutStructure {
    VkStructureType sType;
    struct VkBaseOutStructure* pNext;
} VkBaseOutStructure;

typedef enum VkFormat {
    VK_FORMAT_UNDEFINED = 0,
    VK_FORMAT_R8G8B8A8_UNORM = 37,
    VK_FORMAT_R8G8B8A8_SRGB = 43,
    VK_FORMAT_B8G8R8A8_UNORM = 44,
    VK_FORMAT_B8G8R8A8_SRGB = 50,
    VK_FORMAT_A2R10G10B10_UNORM_PACK32 = 58,
    VK_FORMAT_A2B10G10R10_UNORM_PACK32 = 64,
    VK_FORMAT_R16_UNORM = 70,
    VK_FORMAT_R16_SFLOAT = 76,
    VK_FORMAT_R16G16_UNORM = 77,
    VK_FORMAT_R16G16_SNORM = 78,
    VK_FORMAT_R16G16_SFLOAT = 83,
    VK_FORMAT_R16G16B16A16_UNORM = 91,
    VK_FORMAT_R16G16B16A16_SFLOAT = 97,
    VK_FORMAT_R32_SFLOAT = 100,
    VK_FORMAT_R32G32_SFLOAT = 103,
    VK_FORMAT_D16_UNORM = 124,
    VK_FORMAT_X8_D24_UNORM_PACK32 = 125,
    VK_FORMAT_D32_SFLOAT = 126,
    VK_FORMAT_D24_UNORM_S8_UINT = 129,
    VK_FORMAT_D32_SFLOAT_S8_UINT = 130
} VkFormat;

typedef enum VkImageLayout {
    VK_IMAGE_LAYOUT_UNDEFINED = 0,
    VK_IMAGE_LAYOUT_GENERAL = 1,
    VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL = 2,
    VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL = 3,
    VK_IMAGE_LAYOUT_DEPTH_STENCIL_READ_ONLY_OPTIMAL = 4,
    VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL = 5,
    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL = 6,
    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL = 7,
    VK_IMAGE_LAYOUT_PRESENT_SRC_KHR = 1000001002
} VkImageLayout;

typedef enum VkSharingMode {
    VK_SHARING_MODE_EXCLUSIVE = 0,
    VK_SHARING_MODE_CONCURRENT = 1
} VkSharingMode;

typedef enum VkImageAspectFlagBits {
    VK_IMAGE_ASPECT_COLOR_BIT = 0x00000001,
    VK_IMAGE_ASPECT_DEPTH_BIT = 0x00000002,
    VK_IMAGE_ASPECT_STENCIL_BIT = 0x00000004
} VkImageAspectFlagBits;

typedef enum VkImageUsageFlagBits {
    VK_IMAGE_USAGE_TRANSFER_SRC_BIT = 0x00000001,
    VK_IMAGE_USAGE_TRANSFER_DST_BIT = 0x00000002,
    VK_IMAGE_USAGE_SAMPLED_BIT = 0x00000004,
    VK_IMAGE_USAGE_STORAGE_BIT = 0x00000008,
    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT = 0x00000010
} VkImageUsageFlagBits;

typedef enum VkBufferUsageFlagBits {
    VK_BUFFER_USAGE_TRANSFER_SRC_BIT = 0x00000001,
    VK_BUFFER_USAGE_TRANSFER_DST_BIT = 0x00000002
} VkBufferUsageFlagBits;

typedef enum VkMemoryPropertyFlagBits {
    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT = 0x00000001,
    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT = 0x00000002,
    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT = 0x00000004
} VkMemoryPropertyFlagBits;

typedef enum VkPipelineStageFlagBits {
    VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT = 0x00000001,
    VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT = 0x00000800,
    VK_PIPELINE_STAGE_TRANSFER_BIT = 0x00001000,
    VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT = 0x00002000,
    VK_PIPELINE_STAGE_ALL_COMMANDS_BIT = 0x00010000
} VkPipelineStageFlagBits;

typedef enum VkAccessFlagBits {
    VK_ACCESS_SHADER_READ_BIT = 0x00000020,
    VK_ACCESS_SHADER_WRITE_BIT = 0x00000040,
    VK_ACCESS_TRANSFER_READ_BIT = 0x00000800,
    VK_ACCESS_TRANSFER_WRITE_BIT = 0x00001000,
    VK_ACCESS_MEMORY_READ_BIT = 0x00008000,
    VK_ACCESS_MEMORY_WRITE_BIT = 0x00010000
} VkAccessFlagBits;

typedef enum VkCommandPoolCreateFlagBits {
    VK_COMMAND_POOL_CREATE_TRANSIENT_BIT = 0x00000001,
    VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT = 0x00000002
} VkCommandPoolCreateFlagBits;

typedef enum VkCommandBufferLevel {
    VK_COMMAND_BUFFER_LEVEL_PRIMARY = 0,
    VK_COMMAND_BUFFER_LEVEL_SECONDARY = 1
} VkCommandBufferLevel;

typedef enum VkCommandBufferUsageFlagBits {
    VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT = 0x00000001
} VkCommandBufferUsageFlagBits;

typedef enum VkSemaphoreType {
    VK_SEMAPHORE_TYPE_BINARY = 0,
    VK_SEMAPHORE_TYPE_TIMELINE = 1
} VkSemaphoreType;

typedef enum VkExternalMemoryHandleTypeFlagBits {
    VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_HEAP_BIT = 0x00000020u,
    VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE_BIT = 0x00000040u
} VkExternalMemoryHandleTypeFlagBits;

typedef enum VkExternalSemaphoreHandleTypeFlagBits {
    VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE_BIT = 0x00000008u
} VkExternalSemaphoreHandleTypeFlagBits;

typedef enum VkColorSpaceKHR {
    VK_COLOR_SPACE_SRGB_NONLINEAR_KHR = 0,
    VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT = 1000104002,
    VK_COLOR_SPACE_HDR10_ST2084_EXT = 1000104008,
    VK_COLOR_SPACE_EXTENDED_SRGB_NONLINEAR_EXT = 1000104014
} VkColorSpaceKHR;

typedef struct VkExtent2D {
    uint32_t width;
    uint32_t height;
} VkExtent2D;

typedef struct VkExtent3D {
    uint32_t width;
    uint32_t height;
    uint32_t depth;
} VkExtent3D;

typedef struct VkOffset3D {
    int32_t x;
    int32_t y;
    int32_t z;
} VkOffset3D;

typedef struct VkImageSubresourceLayers {
    VkFlags  aspectMask;
    uint32_t mipLevel;
    uint32_t baseArrayLayer;
    uint32_t layerCount;
} VkImageSubresourceLayers;

typedef struct VkImageSubresourceRange {
    VkFlags  aspectMask;
    uint32_t baseMipLevel;
    uint32_t levelCount;
    uint32_t baseArrayLayer;
    uint32_t layerCount;
} VkImageSubresourceRange;

typedef struct VkBufferImageCopy {
    VkDeviceSize             bufferOffset;
    uint32_t                 bufferRowLength;
    uint32_t                 bufferImageHeight;
    VkImageSubresourceLayers imageSubresource;
    VkOffset3D               imageOffset;
    VkExtent3D               imageExtent;
} VkBufferImageCopy;
static_assert(sizeof(VkBufferImageCopy) == 56, "VkBufferImageCopy ABI size mismatch");

typedef struct VkImageMemoryBarrier {
    VkStructureType         sType;
    const void*             pNext;
    VkFlags                 srcAccessMask;
    VkFlags                 dstAccessMask;
    VkImageLayout           oldLayout;
    VkImageLayout           newLayout;
    uint32_t                srcQueueFamilyIndex;
    uint32_t                dstQueueFamilyIndex;
    VkImage                 image;
    VkImageSubresourceRange subresourceRange;
} VkImageMemoryBarrier;
static_assert(sizeof(VkImageMemoryBarrier) == 72, "VkImageMemoryBarrier ABI size mismatch");

// x64 fields consumed by the capture tracker.
struct VkImageCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    uint32_t imageType;
    VkFormat format;
    VkExtent3D extent;
    uint32_t mipLevels, arrayLayers, samples, tiling;
    VkFlags usage;
    VkSharingMode sharingMode;
    uint32_t queueFamilyIndexCount;
    const uint32_t* pQueueFamilyIndices;
    VkImageLayout initialLayout;
};
struct VkImageMemoryBarrier2 {
    VkStructureType sType;
    const void* pNext;
    VkFlags64 srcStageMask, srcAccessMask, dstStageMask, dstAccessMask;
    VkImageLayout oldLayout, newLayout;
    uint32_t srcQueueFamilyIndex, dstQueueFamilyIndex;
    VkImage image;
    VkImageSubresourceRange subresourceRange;
};
struct VkDependencyInfo {
    VkStructureType sType;
    const void* pNext;
    VkFlags dependencyFlags;
    uint32_t memoryBarrierCount;
    const void* pMemoryBarriers;
    uint32_t bufferMemoryBarrierCount;
    const void* pBufferMemoryBarriers;
    uint32_t imageMemoryBarrierCount;
    const VkImageMemoryBarrier2* pImageMemoryBarriers;
};
static_assert(sizeof(VkImageCreateInfo) == 88, "VkImageCreateInfo ABI mismatch");
static_assert(sizeof(VkImageMemoryBarrier2) == 96, "VkImageMemoryBarrier2 ABI mismatch");
static_assert(sizeof(VkDependencyInfo) == 64, "VkDependencyInfo ABI mismatch");
using PFN_vkCreateImage = VkResult (VKAPI_PTR *)(VkDevice, const VkImageCreateInfo*, const void*, VkImage*);
using PFN_vkDestroyImage = void (VKAPI_PTR *)(VkDevice, VkImage, const void*);
using PFN_vkCmdPipelineBarrier2 = void (VKAPI_PTR *)(VkCommandBuffer, const VkDependencyInfo*);

typedef struct VkExtensionProperties {
    char     extensionName[VK_MAX_EXTENSION_NAME_SIZE];
    uint32_t specVersion;
} VkExtensionProperties;

typedef struct VkPhysicalDeviceProperties {
    uint32_t    apiVersion;
    uint32_t    driverVersion;
    uint32_t    vendorID;
    uint32_t    deviceID;
    uint32_t    deviceType;
    char        deviceName[VK_MAX_PHYSICAL_DEVICE_NAME_SIZE];
    uint8_t     pipelineCacheUUID[VK_UUID_SIZE];
    alignas(8) uint8_t limits[504];
    uint32_t    sparseProperties[5];
} VkPhysicalDeviceProperties;
static_assert(sizeof(VkPhysicalDeviceProperties) == 824, "VkPhysicalDeviceProperties ABI size mismatch");

typedef struct VkPhysicalDeviceProperties2 {
    VkStructureType            sType;
    void*                      pNext;
    VkPhysicalDeviceProperties properties;
} VkPhysicalDeviceProperties2;

typedef struct VkPhysicalDeviceIDProperties {
    VkStructureType sType;
    void*           pNext;
    uint8_t         deviceUUID[VK_UUID_SIZE];
    uint8_t         driverUUID[VK_UUID_SIZE];
    uint8_t         deviceLUID[VK_LUID_SIZE];
    uint32_t        deviceNodeMask;
    VkBool32        deviceLUIDValid;
} VkPhysicalDeviceIDProperties;
static_assert(sizeof(VkPhysicalDeviceIDProperties) == 64, "VkPhysicalDeviceIDProperties ABI size mismatch");

typedef struct VkMemoryType {
    VkFlags  propertyFlags;
    uint32_t heapIndex;
} VkMemoryType;

typedef struct VkMemoryHeap {
    VkDeviceSize size;
    VkFlags      flags;
} VkMemoryHeap;

typedef struct VkPhysicalDeviceMemoryProperties {
    uint32_t     memoryTypeCount;
    VkMemoryType memoryTypes[VK_MAX_MEMORY_TYPES];
    uint32_t     memoryHeapCount;
    VkMemoryHeap memoryHeaps[VK_MAX_MEMORY_HEAPS];
} VkPhysicalDeviceMemoryProperties;
static_assert(sizeof(VkPhysicalDeviceMemoryProperties) == 520, "VkPhysicalDeviceMemoryProperties ABI size mismatch");

typedef struct VkMemoryRequirements {
    VkDeviceSize size;
    VkDeviceSize alignment;
    uint32_t     memoryTypeBits;
} VkMemoryRequirements;

typedef struct VkPhysicalDeviceVulkan12Features {
    VkStructureType sType;
    void*           pNext;
    VkBool32        samplerMirrorClampToEdge;
    VkBool32        drawIndirectCount;
    VkBool32        storageBuffer8BitAccess;
    VkBool32        uniformAndStorageBuffer8BitAccess;
    VkBool32        storagePushConstant8;
    VkBool32        shaderBufferInt64Atomics;
    VkBool32        shaderSharedInt64Atomics;
    VkBool32        shaderFloat16;
    VkBool32        shaderInt8;
    VkBool32        descriptorIndexing;
    VkBool32        shaderInputAttachmentArrayDynamicIndexing;
    VkBool32        shaderUniformTexelBufferArrayDynamicIndexing;
    VkBool32        shaderStorageTexelBufferArrayDynamicIndexing;
    VkBool32        shaderUniformBufferArrayNonUniformIndexing;
    VkBool32        shaderSampledImageArrayNonUniformIndexing;
    VkBool32        shaderStorageBufferArrayNonUniformIndexing;
    VkBool32        shaderStorageImageArrayNonUniformIndexing;
    VkBool32        shaderInputAttachmentArrayNonUniformIndexing;
    VkBool32        shaderUniformTexelBufferArrayNonUniformIndexing;
    VkBool32        shaderStorageTexelBufferArrayNonUniformIndexing;
    VkBool32        descriptorBindingUniformBufferUpdateAfterBind;
    VkBool32        descriptorBindingSampledImageUpdateAfterBind;
    VkBool32        descriptorBindingStorageImageUpdateAfterBind;
    VkBool32        descriptorBindingStorageBufferUpdateAfterBind;
    VkBool32        descriptorBindingUniformTexelBufferUpdateAfterBind;
    VkBool32        descriptorBindingStorageTexelBufferUpdateAfterBind;
    VkBool32        descriptorBindingUpdateUnusedWhilePending;
    VkBool32        descriptorBindingPartiallyBound;
    VkBool32        descriptorBindingVariableDescriptorCount;
    VkBool32        runtimeDescriptorArray;
    VkBool32        samplerFilterMinmax;
    VkBool32        scalarBlockLayout;
    VkBool32        imagelessFramebuffer;
    VkBool32        uniformBufferStandardLayout;
    VkBool32        shaderSubgroupExtendedTypes;
    VkBool32        separateDepthStencilLayouts;
    VkBool32        hostQueryReset;
    VkBool32        timelineSemaphore;
    VkBool32        bufferDeviceAddress;
    VkBool32        bufferDeviceAddressCaptureReplay;
    VkBool32        bufferDeviceAddressMultiDevice;
    VkBool32        vulkanMemoryModel;
    VkBool32        vulkanMemoryModelDeviceScope;
    VkBool32        vulkanMemoryModelAvailabilityVisibilityChains;
    VkBool32        shaderOutputViewportIndex;
    VkBool32        shaderOutputLayer;
    VkBool32        subgroupBroadcastDynamicId;
} VkPhysicalDeviceVulkan12Features;

typedef struct VkPhysicalDeviceTimelineSemaphoreFeatures {
    VkStructureType sType;
    void*           pNext;
    VkBool32        timelineSemaphore;
} VkPhysicalDeviceTimelineSemaphoreFeatures;
static_assert(sizeof(VkPhysicalDeviceTimelineSemaphoreFeatures) == 24, "VkPhysicalDeviceTimelineSemaphoreFeatures ABI mismatch");

typedef struct VkDeviceQueueCreateInfo {
    VkStructureType sType;
    const void*     pNext;
    VkFlags         flags;
    uint32_t        queueFamilyIndex;
    uint32_t        queueCount;
    const float*    pQueuePriorities;
} VkDeviceQueueCreateInfo;

typedef struct VkDeviceCreateInfo {
    VkStructureType                sType;
    const void*                    pNext;
    VkFlags                        flags;
    uint32_t                       queueCreateInfoCount;
    const VkDeviceQueueCreateInfo* pQueueCreateInfos;
    uint32_t                       enabledLayerCount;
    const char* const*             ppEnabledLayerNames;
    uint32_t                       enabledExtensionCount;
    const char* const*             ppEnabledExtensionNames;
    const void*                    pEnabledFeatures;
} VkDeviceCreateInfo;

typedef struct VkDeviceQueueInfo2 {
    VkStructureType sType;
    const void*     pNext;
    VkFlags         flags;
    uint32_t        queueFamilyIndex;
    uint32_t        queueIndex;
} VkDeviceQueueInfo2;
static_assert(sizeof(VkDeviceQueueInfo2) == 32, "VkDeviceQueueInfo2 ABI size mismatch");

typedef struct VkApplicationInfo {
    VkStructureType sType;
    const void*     pNext;
    const char*     pApplicationName;
    uint32_t        applicationVersion;
    const char*     pEngineName;
    uint32_t        engineVersion;
    uint32_t        apiVersion;
} VkApplicationInfo;

typedef struct VkPhysicalDeviceGroupProperties {
    VkStructureType  sType;
    void*            pNext;
    uint32_t         physicalDeviceCount;
    VkPhysicalDevice physicalDevices[VK_MAX_DEVICE_GROUP_SIZE];
    VkBool32         subsetAllocation;
} VkPhysicalDeviceGroupProperties;
static_assert(sizeof(VkPhysicalDeviceGroupProperties) == 288, "VkPhysicalDeviceGroupProperties ABI mismatch");

typedef struct VkInstanceCreateInfo {
    VkStructureType    sType;
    const void*        pNext;
    VkFlags            flags;
    const void*        pApplicationInfo;
    uint32_t           enabledLayerCount;
    const char* const* ppEnabledLayerNames;
    uint32_t           enabledExtensionCount;
    const char* const* ppEnabledExtensionNames;
} VkInstanceCreateInfo;

typedef struct VkCommandPoolCreateInfo {
    VkStructureType sType;
    const void*     pNext;
    VkFlags         flags;
    uint32_t        queueFamilyIndex;
} VkCommandPoolCreateInfo;

typedef struct VkCommandBufferAllocateInfo {
    VkStructureType      sType;
    const void*          pNext;
    VkCommandPool        commandPool;
    VkCommandBufferLevel level;
    uint32_t             commandBufferCount;
} VkCommandBufferAllocateInfo;

typedef struct VkCommandBufferBeginInfo {
    VkStructureType sType;
    const void*     pNext;
    VkFlags         flags;
    const void*     pInheritanceInfo;
} VkCommandBufferBeginInfo;

typedef struct VkBufferCreateInfo {
    VkStructureType sType;
    const void*     pNext;
    VkFlags         flags;
    VkDeviceSize    size;
    VkFlags         usage;
    VkSharingMode   sharingMode;
    uint32_t        queueFamilyIndexCount;
    const uint32_t* pQueueFamilyIndices;
} VkBufferCreateInfo;

typedef struct VkExternalMemoryBufferCreateInfo {
    VkStructureType sType;
    const void*     pNext;
    VkFlags         handleTypes;
} VkExternalMemoryBufferCreateInfo;
static_assert(sizeof(VkExternalMemoryBufferCreateInfo) == 24, "VkExternalMemoryBufferCreateInfo ABI mismatch");

typedef struct VkMemoryDedicatedAllocateInfo {
    VkStructureType sType;
    const void*     pNext;
    VkImage         image;
    VkBuffer        buffer;
} VkMemoryDedicatedAllocateInfo;
static_assert(sizeof(VkMemoryDedicatedAllocateInfo) == 32, "VkMemoryDedicatedAllocateInfo ABI mismatch");

typedef struct VkImportMemoryWin32HandleInfoKHR {
    VkStructureType sType;
    const void*     pNext;
    VkFlags         handleType;
    HANDLE          handle;
    LPCWSTR         name;
} VkImportMemoryWin32HandleInfoKHR;
static_assert(sizeof(VkImportMemoryWin32HandleInfoKHR) == 40, "VkImportMemoryWin32HandleInfoKHR ABI mismatch");

typedef struct VkMemoryWin32HandlePropertiesKHR {
    VkStructureType sType;
    void*           pNext;
    uint32_t        memoryTypeBits;
} VkMemoryWin32HandlePropertiesKHR;
static_assert(sizeof(VkMemoryWin32HandlePropertiesKHR) == 24, "VkMemoryWin32HandlePropertiesKHR ABI mismatch");

typedef struct VkMemoryAllocateInfo {
    VkStructureType sType;
    const void*     pNext;
    VkDeviceSize    allocationSize;
    uint32_t        memoryTypeIndex;
} VkMemoryAllocateInfo;

typedef struct VkSemaphoreCreateInfo {
    VkStructureType sType;
    const void*     pNext;
    VkFlags         flags;
} VkSemaphoreCreateInfo;

typedef struct VkSemaphoreTypeCreateInfo {
    VkStructureType sType;
    const void*     pNext;
    VkSemaphoreType semaphoreType;
    uint64_t        initialValue;
} VkSemaphoreTypeCreateInfo;
static_assert(sizeof(VkSemaphoreTypeCreateInfo) == 32, "VkSemaphoreTypeCreateInfo ABI mismatch");

typedef struct VkImportSemaphoreWin32HandleInfoKHR {
    VkStructureType sType;
    const void*     pNext;
    VkSemaphore     semaphore;
    VkFlags         flags;
    VkFlags         handleType;
    HANDLE          handle;
    LPCWSTR         name;
} VkImportSemaphoreWin32HandleInfoKHR;
static_assert(sizeof(VkImportSemaphoreWin32HandleInfoKHR) == 48, "VkImportSemaphoreWin32HandleInfoKHR ABI mismatch");

typedef struct VkSubmitInfo {
    VkStructureType    sType;
    const void*        pNext;
    uint32_t           waitSemaphoreCount;
    const VkSemaphore* pWaitSemaphores;
    const VkFlags*     pWaitDstStageMask;
    uint32_t           commandBufferCount;
    const VkCommandBuffer* pCommandBuffers;
    uint32_t           signalSemaphoreCount;
    const VkSemaphore* pSignalSemaphores;
} VkSubmitInfo;

typedef struct VkTimelineSemaphoreSubmitInfo {
    VkStructureType sType;
    const void*     pNext;
    uint32_t        waitSemaphoreValueCount;
    const uint64_t* pWaitSemaphoreValues;
    uint32_t        signalSemaphoreValueCount;
    const uint64_t* pSignalSemaphoreValues;
} VkTimelineSemaphoreSubmitInfo;
static_assert(sizeof(VkTimelineSemaphoreSubmitInfo) == 48, "VkTimelineSemaphoreSubmitInfo ABI mismatch");

typedef struct VkSemaphoreSubmitInfo {
    VkStructureType sType;
    const void*     pNext;
    VkSemaphore     semaphore;
    uint64_t        value;
    VkFlags64       stageMask;
    uint32_t        deviceIndex;
} VkSemaphoreSubmitInfo;
static_assert(sizeof(VkSemaphoreSubmitInfo) == 48, "VkSemaphoreSubmitInfo ABI mismatch");

typedef struct VkCommandBufferSubmitInfo {
    VkStructureType sType;
    const void*     pNext;
    VkCommandBuffer commandBuffer;
    uint32_t        deviceMask;
} VkCommandBufferSubmitInfo;
static_assert(sizeof(VkCommandBufferSubmitInfo) == 32, "VkCommandBufferSubmitInfo ABI mismatch");

typedef struct VkSubmitInfo2 {
    VkStructureType                  sType;
    const void*                      pNext;
    VkFlags                          flags;
    uint32_t                         waitSemaphoreInfoCount;
    const VkSemaphoreSubmitInfo*     pWaitSemaphoreInfos;
    uint32_t                         commandBufferInfoCount;
    const VkCommandBufferSubmitInfo* pCommandBufferInfos;
    uint32_t                         signalSemaphoreInfoCount;
    const VkSemaphoreSubmitInfo*     pSignalSemaphoreInfos;
} VkSubmitInfo2;
static_assert(sizeof(VkSubmitInfo2) == 64, "VkSubmitInfo2 ABI size mismatch");

typedef struct VkWin32SurfaceCreateInfoKHR {
    VkStructureType sType;
    const void*     pNext;
    VkFlags         flags;
    HINSTANCE       hinstance;
    HWND            hwnd;
} VkWin32SurfaceCreateInfoKHR;
static_assert(sizeof(VkWin32SurfaceCreateInfoKHR) == 40, "VkWin32SurfaceCreateInfoKHR ABI mismatch");

typedef struct VkSurfaceCapabilitiesKHR {
    uint32_t   minImageCount;
    uint32_t   maxImageCount;
    VkExtent2D currentExtent;
    VkExtent2D minImageExtent;
    VkExtent2D maxImageExtent;
    uint32_t   maxImageArrayLayers;
    VkFlags    supportedTransforms;
    uint32_t   currentTransform;
    VkFlags    supportedCompositeAlpha;
    VkFlags    supportedUsageFlags;
} VkSurfaceCapabilitiesKHR;

typedef struct VkSwapchainCreateInfoKHR {
    VkStructureType sType;
    const void*     pNext;
    VkFlags         flags;
    VkSurfaceKHR    surface;
    uint32_t        minImageCount;
    VkFormat        imageFormat;
    VkColorSpaceKHR imageColorSpace;
    VkExtent2D      imageExtent;
    uint32_t        imageArrayLayers;
    VkFlags         imageUsage;
    VkSharingMode   imageSharingMode;
    uint32_t        queueFamilyIndexCount;
    const uint32_t* pQueueFamilyIndices;
    uint32_t        preTransform;
    VkFlags         compositeAlpha;
    uint32_t        presentMode;
    VkBool32        clipped;
    VkSwapchainKHR  oldSwapchain;
} VkSwapchainCreateInfoKHR;
static_assert(sizeof(VkSwapchainCreateInfoKHR) == 104, "VkSwapchainCreateInfoKHR ABI mismatch");

typedef struct VkPresentInfoKHR {
    VkStructureType       sType;
    const void*           pNext;
    uint32_t              waitSemaphoreCount;
    const VkSemaphore*    pWaitSemaphores;
    uint32_t              swapchainCount;
    const VkSwapchainKHR* pSwapchains;
    const uint32_t*       pImageIndices;
    VkResult*             pResults;
} VkPresentInfoKHR;
static_assert(sizeof(VkPresentInfoKHR) == 64, "VkPresentInfoKHR ABI mismatch");

// ============================================================================
// Khronos Vulkan Loader-Layer Interface Structures
// ============================================================================
typedef PFN_vkVoidFunction (VKAPI_PTR *PFN_vkGetInstanceProcAddr)(VkInstance instance, const char* pName);
typedef PFN_vkVoidFunction (VKAPI_PTR *PFN_vkGetDeviceProcAddr)(VkDevice device, const char* pName);
typedef PFN_vkVoidFunction (VKAPI_PTR *PFN_GetPhysicalDeviceProcAddr)(VkInstance instance, const char* pName);

typedef enum VkNegotiateLayerStructType {
    LAYER_NEGOTIATE_UNINTIALIZED = 0,
    LAYER_NEGOTIATE_INTERFACE_STRUCT = 1
} VkNegotiateLayerStructType;

typedef struct VkNegotiateLayerInterface {
    VkNegotiateLayerStructType    sType;
    void*                         pNext;
    uint32_t                      loaderLayerInterfaceVersion;
    PFN_vkGetInstanceProcAddr     pfnGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr       pfnGetDeviceProcAddr;
    PFN_GetPhysicalDeviceProcAddr pfnGetPhysicalDeviceProcAddr;
} VkNegotiateLayerInterface;

typedef enum VkLayerFunction_ {
    VK_LAYER_LINK_INFO = 0,
    VK_LOADER_DATA_CALLBACK = 1
} VkLayerFunction;

typedef struct VkLayerInstanceLink_ {
    struct VkLayerInstanceLink_*  pNext;
    PFN_vkGetInstanceProcAddr     pfnNextGetInstanceProcAddr;
    PFN_GetPhysicalDeviceProcAddr pfnNextGetPhysicalDeviceProcAddr;
} VkLayerInstanceLink;

typedef VkResult (VKAPI_PTR *PFN_vkSetInstanceLoaderData)(VkInstance instance, void* object);
typedef VkResult (VKAPI_PTR *PFN_vkSetDeviceLoaderData)(VkDevice device, void* object);

typedef struct VkLayerInstanceCreateInfo {
    VkStructureType sType;
    const void*     pNext;
    VkLayerFunction function;
    union {
        VkLayerInstanceLink*        pLayerInfo;
        PFN_vkSetInstanceLoaderData pfnSetInstanceLoaderData;
    } u;
} VkLayerInstanceCreateInfo;

typedef struct VkLayerDeviceLink_ {
    struct VkLayerDeviceLink_* pNext;
    PFN_vkGetInstanceProcAddr  pfnNextGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr    pfnNextGetDeviceProcAddr;
} VkLayerDeviceLink;

typedef struct VkLayerDeviceCreateInfo {
    VkStructureType sType;
    const void*     pNext;
    VkLayerFunction function;
    union {
        VkLayerDeviceLink*        pLayerInfo;
        PFN_vkSetDeviceLoaderData pfnSetDeviceLoaderData;
    } u;
} VkLayerDeviceCreateInfo;

// ============================================================================
// Vulkan Function Pointer Typedefs
// ============================================================================
typedef VkResult (VKAPI_PTR *PFN_vkEnumerateInstanceExtensionProperties)(const char*, uint32_t*, VkExtensionProperties*);
typedef VkResult (VKAPI_PTR *PFN_vkCreateInstance)(const VkInstanceCreateInfo*, const void*, VkInstance*);
typedef void     (VKAPI_PTR *PFN_vkDestroyInstance)(VkInstance, const void*);
typedef VkResult (VKAPI_PTR *PFN_vkEnumeratePhysicalDevices)(VkInstance, uint32_t*, VkPhysicalDevice*);
typedef VkResult (VKAPI_PTR *PFN_vkEnumeratePhysicalDeviceGroups)(VkInstance, uint32_t*, VkPhysicalDeviceGroupProperties*);
typedef void     (VKAPI_PTR *PFN_vkGetPhysicalDeviceProperties)(VkPhysicalDevice, VkPhysicalDeviceProperties*);
typedef void     (VKAPI_PTR *PFN_vkGetPhysicalDeviceProperties2)(VkPhysicalDevice, VkPhysicalDeviceProperties2*);
typedef void     (VKAPI_PTR *PFN_vkGetPhysicalDeviceMemoryProperties)(VkPhysicalDevice, VkPhysicalDeviceMemoryProperties*);
typedef VkResult (VKAPI_PTR *PFN_vkEnumerateDeviceExtensionProperties)(VkPhysicalDevice, const char*, uint32_t*, VkExtensionProperties*);
typedef VkResult (VKAPI_PTR *PFN_vkCreateDevice)(VkPhysicalDevice, const VkDeviceCreateInfo*, const void*, VkDevice*);
typedef void     (VKAPI_PTR *PFN_vkDestroyDevice)(VkDevice, const void*);
typedef void     (VKAPI_PTR *PFN_vkGetDeviceQueue)(VkDevice, uint32_t, uint32_t, VkQueue*);
typedef void     (VKAPI_PTR *PFN_vkGetDeviceQueue2)(VkDevice, const VkDeviceQueueInfo2*, VkQueue*);

typedef VkResult (VKAPI_PTR *PFN_vkCreateWin32SurfaceKHR)(VkInstance, const VkWin32SurfaceCreateInfoKHR*, const void*, VkSurfaceKHR*);
typedef void     (VKAPI_PTR *PFN_vkDestroySurfaceKHR)(VkInstance, VkSurfaceKHR, const void*);
typedef VkResult (VKAPI_PTR *PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)(VkPhysicalDevice, VkSurfaceKHR, VkSurfaceCapabilitiesKHR*);
typedef VkResult (VKAPI_PTR *PFN_vkCreateSwapchainKHR)(VkDevice, const VkSwapchainCreateInfoKHR*, const void*, VkSwapchainKHR*);
typedef void     (VKAPI_PTR *PFN_vkDestroySwapchainKHR)(VkDevice, VkSwapchainKHR, const void*);
typedef VkResult (VKAPI_PTR *PFN_vkGetSwapchainImagesKHR)(VkDevice, VkSwapchainKHR, uint32_t*, VkImage*);
typedef VkResult (VKAPI_PTR *PFN_vkQueuePresentKHR)(VkQueue, const VkPresentInfoKHR*);

typedef VkResult (VKAPI_PTR *PFN_vkCreateCommandPool)(VkDevice, const VkCommandPoolCreateInfo*, const void*, VkCommandPool*);
typedef void     (VKAPI_PTR *PFN_vkDestroyCommandPool)(VkDevice, VkCommandPool, const void*);
typedef VkResult (VKAPI_PTR *PFN_vkAllocateCommandBuffers)(VkDevice, const VkCommandBufferAllocateInfo*, VkCommandBuffer*);
typedef void     (VKAPI_PTR *PFN_vkFreeCommandBuffers)(VkDevice, VkCommandPool, uint32_t, const VkCommandBuffer*);
typedef VkResult (VKAPI_PTR *PFN_vkResetCommandBuffer)(VkCommandBuffer, VkFlags);
typedef VkResult (VKAPI_PTR *PFN_vkBeginCommandBuffer)(VkCommandBuffer, const VkCommandBufferBeginInfo*);
typedef VkResult (VKAPI_PTR *PFN_vkEndCommandBuffer)(VkCommandBuffer);

typedef VkResult (VKAPI_PTR *PFN_vkCreateBuffer)(VkDevice, const VkBufferCreateInfo*, const void*, VkBuffer*);
typedef void     (VKAPI_PTR *PFN_vkDestroyBuffer)(VkDevice, VkBuffer, const void*);
typedef void     (VKAPI_PTR *PFN_vkGetBufferMemoryRequirements)(VkDevice, VkBuffer, VkMemoryRequirements*);
typedef VkResult (VKAPI_PTR *PFN_vkAllocateMemory)(VkDevice, const VkMemoryAllocateInfo*, const void*, VkDeviceMemory*);
typedef void     (VKAPI_PTR *PFN_vkFreeMemory)(VkDevice, VkDeviceMemory, const void*);
typedef VkResult (VKAPI_PTR *PFN_vkBindBufferMemory)(VkDevice, VkBuffer, VkDeviceMemory, VkDeviceSize);
typedef VkResult (VKAPI_PTR *PFN_vkGetMemoryWin32HandlePropertiesKHR)(VkDevice, VkFlags, HANDLE, VkMemoryWin32HandlePropertiesKHR*);

typedef VkResult (VKAPI_PTR *PFN_vkCreateSemaphore)(VkDevice, const VkSemaphoreCreateInfo*, const void*, VkSemaphore*);
typedef void     (VKAPI_PTR *PFN_vkDestroySemaphore)(VkDevice, VkSemaphore, const void*);
typedef VkResult (VKAPI_PTR *PFN_vkImportSemaphoreWin32HandleKHR)(VkDevice, const VkImportSemaphoreWin32HandleInfoKHR*);
typedef VkResult (VKAPI_PTR *PFN_vkGetSemaphoreCounterValue)(VkDevice, VkSemaphore, uint64_t*);

typedef VkResult (VKAPI_PTR *PFN_vkQueueSubmit)(VkQueue, uint32_t, const VkSubmitInfo*, VkFence);
typedef VkResult (VKAPI_PTR *PFN_vkQueueSubmit2)(VkQueue, uint32_t, const VkSubmitInfo2*, VkFence);
typedef VkResult (VKAPI_PTR *PFN_vkQueueWaitIdle)(VkQueue);
typedef VkResult (VKAPI_PTR *PFN_vkDeviceWaitIdle)(VkDevice);

typedef void (VKAPI_PTR *PFN_vkCmdPipelineBarrier)(
    VkCommandBuffer, VkFlags, VkFlags, VkFlags,
    uint32_t, const void*, uint32_t, const void*, uint32_t, const VkImageMemoryBarrier*);
typedef void (VKAPI_PTR *PFN_vkCmdCopyImageToBuffer)(
    VkCommandBuffer, VkImage, VkImageLayout, VkBuffer, uint32_t, const VkBufferImageCopy*);

// ============================================================================
// NVIDIA NGX Vulkan Resource Descriptors (nvsdk_ngx_vk.h layout)
// ============================================================================
typedef enum NVSDK_NGX_Resource_VK_Type {
    NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW = 0,
    NVSDK_NGX_RESOURCE_VK_TYPE_VK_BUFFER    = 1
} NVSDK_NGX_Resource_VK_Type;

typedef struct NVSDK_NGX_ImageViewInfo_VK {
    VkImageView             ImageView;
    VkImage                 Image;
    VkImageSubresourceRange SubresourceRange;
    VkFormat                Format;
    unsigned int            Width;
    unsigned int            Height;
} NVSDK_NGX_ImageViewInfo_VK;

typedef struct NVSDK_NGX_BufferInfo_VK {
    VkBuffer     Buffer;
    unsigned int SizeInBytes;
} NVSDK_NGX_BufferInfo_VK;

typedef struct NVSDK_NGX_Resource_VK {
    union {
        NVSDK_NGX_ImageViewInfo_VK ImageViewInfo;
        NVSDK_NGX_BufferInfo_VK    BufferInfo;
    } Resource;
    NVSDK_NGX_Resource_VK_Type Type;
    bool                       ReadWrite;
} NVSDK_NGX_Resource_VK;
