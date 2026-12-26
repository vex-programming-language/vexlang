#include "vex_gpu_vulkan.h"

#include <dlfcn.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__has_include)
#if __has_include(<vulkan/vulkan.h>)
#define VK_NO_PROTOTYPES 1
#include <vulkan/vulkan.h>
#define VEX_HAS_VULKAN_HEADERS 1
#endif
#endif

#if defined(VEX_HAS_VULKAN_HEADERS) && !defined(VEX_SOFTWARE_ONLY) && !defined(VEX_FORCE_METAL)

/**
 * Internal Vulkan dynamic-loader device state holding instance, device, compute queue,
 * command pool, and a 16-byte dummy storage buffer for unused descriptor slots.
 */
typedef struct VulkanShimDevice {
    void *loaderLib;
    PFN_vkGetInstanceProcAddr pGetInstanceProcAddr;
    PFN_vkGetDeviceProcAddr pGetDeviceProcAddr;
    PFN_vkDestroyInstance pDestroyInstance;
    PFN_vkEnumeratePhysicalDevices pEnumeratePhysicalDevices;
    PFN_vkGetPhysicalDeviceProperties pGetPhysicalDeviceProperties;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties pGetPhysicalDeviceQueueFamilyProperties;
    PFN_vkGetPhysicalDeviceMemoryProperties pGetPhysicalDeviceMemoryProperties;
    PFN_vkCreateDevice pCreateDevice;
    PFN_vkDestroyDevice pDestroyDevice;
    PFN_vkGetDeviceQueue pGetDeviceQueue;
    PFN_vkDeviceWaitIdle pDeviceWaitIdle;
    PFN_vkQueueSubmit pQueueSubmit;
    PFN_vkQueueWaitIdle pQueueWaitIdle;
    PFN_vkCreateCommandPool pCreateCommandPool;
    PFN_vkDestroyCommandPool pDestroyCommandPool;
    PFN_vkAllocateCommandBuffers pAllocateCommandBuffers;
    PFN_vkFreeCommandBuffers pFreeCommandBuffers;
    PFN_vkBeginCommandBuffer pBeginCommandBuffer;
    PFN_vkEndCommandBuffer pEndCommandBuffer;
    PFN_vkCmdBindPipeline pCmdBindPipeline;
    PFN_vkCmdBindDescriptorSets pCmdBindDescriptorSets;
    PFN_vkCmdDispatch pCmdDispatch;
    PFN_vkCreateBuffer pCreateBuffer;
    PFN_vkDestroyBuffer pDestroyBuffer;
    PFN_vkGetBufferMemoryRequirements pGetBufferMemoryRequirements;
    PFN_vkAllocateMemory pAllocateMemory;
    PFN_vkFreeMemory pFreeMemory;
    PFN_vkBindBufferMemory pBindBufferMemory;
    PFN_vkMapMemory pMapMemory;
    PFN_vkUnmapMemory pUnmapMemory;
    PFN_vkCreateShaderModule pCreateShaderModule;
    PFN_vkDestroyShaderModule pDestroyShaderModule;
    PFN_vkCreateDescriptorSetLayout pCreateDescriptorSetLayout;
    PFN_vkDestroyDescriptorSetLayout pDestroyDescriptorSetLayout;
    PFN_vkCreatePipelineLayout pCreatePipelineLayout;
    PFN_vkDestroyPipelineLayout pDestroyPipelineLayout;
    PFN_vkCreateComputePipelines pCreateComputePipelines;
    PFN_vkDestroyPipeline pDestroyPipeline;
    PFN_vkCreateDescriptorPool pCreateDescriptorPool;
    PFN_vkDestroyDescriptorPool pDestroyDescriptorPool;
    PFN_vkAllocateDescriptorSets pAllocateDescriptorSets;
    PFN_vkUpdateDescriptorSets pUpdateDescriptorSets;

    VkInstance instance;
    VkPhysicalDevice physDev;
    VkDevice device;
    VkQueue computeQueue;
    u32 computeQueueFamily;
    VkCommandPool cmdPool;
    VkPhysicalDeviceMemoryProperties memProps;
    VkBuffer dummyBuffer;
    VkDeviceMemory dummyMemory;

    char nameBuf[256];
    u64 maxBufferBytes;
    bool unifiedMemory;
} VulkanShimDevice;

/**
 * Internal Vulkan host-visible storage buffer state.
 */
typedef struct VulkanShimBuffer {
    VulkanShimDevice *dev;
    VkBuffer buffer;
    VkDeviceMemory memory;
    u8 *mapped;
    bytes sizeBytes;
} VulkanShimBuffer;

/**
 * Internal Vulkan 2D texture backing state.
 */
typedef struct VulkanShimTexture {
    u8 *pixels;
    u32 width;
    u32 height;
    u32 pixelFormat;
    bytes bpp;
} VulkanShimTexture;

/**
 * Internal Vulkan compute pipeline state (3 storage buffer bindings: 0, 1, 2).
 */
typedef struct VulkanShimCompute {
    VulkanShimDevice *dev;
    VkShaderModule shaderModule;
    VkDescriptorSetLayout descSetLayout;
    VkPipelineLayout pipeLayout;
    VkPipeline pipeline;
} VulkanShimCompute;

static bytes VulkanShim_bpp(u32 fmt)
{
    switch (fmt) {
        case 0u:  return 4u;
        case 1u:  return 4u;
        case 2u:  return 8u;
        case 3u:  return 16u;
        case 4u:  return 4u;
        case 5u:  return 2u;
        case 6u:  return 4u;
        case 7u:  return 4u;
        case 8u:  return 4u;
        case 9u:  return 8u;
        case 10u: return 1u;
        default:  return 4u;
    }
}

static void *VulkanShim_openLoader(void)
{
    static const char *const candidates[6] = {
        "/opt/homebrew/lib/libvulkan.1.dylib",
        "/opt/homebrew/lib/libMoltenVK.dylib",
        "libvulkan.1.dylib",
        "libMoltenVK.dylib",
        "libvulkan.so.1",
        "libvulkan.so"
    };
    for (u32 i = 0u; i < 6u; i = i + 1u) {
        void *lib = dlopen(candidates[i], RTLD_LAZY | RTLD_LOCAL);
        if (lib != NULL) {
            return lib;
        }
    }
    return NULL;
}

static bool VulkanShim_findMemoryType(const VulkanShimDevice *dev, u32 typeBits,
                                      VkMemoryPropertyFlags reqFlags, u32 *outIndex)
{
    for (u32 i = 0u; i < (*dev).memProps.memoryTypeCount; i = i + 1u) {
        u32 bit = (u32) 1u << i;
        if ((typeBits & bit) != 0u &&
            ((*dev).memProps.memoryTypes[i].propertyFlags & reqFlags) == reqFlags) {
            *outIndex = i;
            return true;
        }
    }
    return false;
}

static bool VulkanShim_createRawBuffer(VulkanShimDevice *dev, bytes sizeBytes,
                                       VkBuffer *outBuf, VkDeviceMemory *outMem, u8 **outMapped)
{
    VkBufferCreateInfo bci;
    memset(&bci, 0, sizeof(bci));
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = (VkDeviceSize) sizeBytes;
    bci.usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    VkBuffer buf = VK_NULL_HANDLE;
    if ((*dev).pCreateBuffer((*dev).device, &bci, NULL, &buf) != VK_SUCCESS) {
        return false;
    }

    VkMemoryRequirements req;
    memset(&req, 0, sizeof(req));
    (*dev).pGetBufferMemoryRequirements((*dev).device, buf, &req);

    u32 memIdx = 0u;
    VkMemoryPropertyFlags flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    if (!VulkanShim_findMemoryType(dev, req.memoryTypeBits, flags, &memIdx)) {
        (*dev).pDestroyBuffer((*dev).device, buf, NULL);
        return false;
    }

    VkMemoryAllocateInfo mai;
    memset(&mai, 0, sizeof(mai));
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = memIdx;

    VkDeviceMemory mem = VK_NULL_HANDLE;
    if ((*dev).pAllocateMemory((*dev).device, &mai, NULL, &mem) != VK_SUCCESS) {
        (*dev).pDestroyBuffer((*dev).device, buf, NULL);
        return false;
    }

    if ((*dev).pBindBufferMemory((*dev).device, buf, mem, 0u) != VK_SUCCESS) {
        (*dev).pFreeMemory((*dev).device, mem, NULL);
        (*dev).pDestroyBuffer((*dev).device, buf, NULL);
        return false;
    }

    void *ptr = NULL;
    if (outMapped != NULL) {
        if ((*dev).pMapMemory((*dev).device, mem, 0u, (VkDeviceSize) sizeBytes, 0u, &ptr) != VK_SUCCESS) {
            (*dev).pFreeMemory((*dev).device, mem, NULL);
            (*dev).pDestroyBuffer((*dev).device, buf, NULL);
            return false;
        }
        memset(ptr, 0, sizeBytes);
        *outMapped = (u8*) ptr;
    }

    *outBuf = buf;
    *outMem = mem;
    return true;
}

bool vulkan_is_available(void)
{
    u64 probe = vulkan_device_create();
    if (probe == 0u) {
        return false;
    }
    vulkan_device_destroy(probe);
    return true;
}

u64 vulkan_device_create(void)
{
    void *lib = VulkanShim_openLoader();
    if (lib == NULL) {
        return 0u;
    }
    PFN_vkGetInstanceProcAddr getInstProc = (PFN_vkGetInstanceProcAddr) dlsym(lib, "vkGetInstanceProcAddr");
    if (getInstProc == NULL) {
        dlclose(lib);
        return 0u;
    }

    PFN_vkCreateInstance pCreateInstance = (PFN_vkCreateInstance) getInstProc(VK_NULL_HANDLE, "vkCreateInstance");
    PFN_vkEnumerateInstanceExtensionProperties pEnumExts =
        (PFN_vkEnumerateInstanceExtensionProperties) getInstProc(VK_NULL_HANDLE, "vkEnumerateInstanceExtensionProperties");
    if (pCreateInstance == NULL) {
        dlclose(lib);
        return 0u;
    }

    bool hasPortability = false;
    if (pEnumExts != NULL) {
        u32 extCount = 0u;
        if (pEnumExts(NULL, &extCount, NULL) == VK_SUCCESS && extCount > 0u) {
            VkExtensionProperties *exts = (VkExtensionProperties*) calloc(extCount, sizeof(VkExtensionProperties));
            if (exts != NULL) {
                if (pEnumExts(NULL, &extCount, exts) == VK_SUCCESS) {
                    for (u32 i = 0u; i < extCount; i = i + 1u) {
                        if (strcmp(exts[i].extensionName, "VK_KHR_portability_enumeration") == 0) {
                            hasPortability = true;
                            break;
                        }
                    }
                }
                free(exts);
            }
        }
    }

    VkApplicationInfo appInfo;
    memset(&appInfo, 0, sizeof(appInfo));
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "vexlang";
    appInfo.applicationVersion = 1u;
    appInfo.pEngineName = "graphvex";
    appInfo.engineVersion = 1u;
    appInfo.apiVersion = VK_API_VERSION_1_1;

    const char *portExt = "VK_KHR_portability_enumeration";
    VkInstanceCreateInfo ici;
    memset(&ici, 0, sizeof(ici));
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &appInfo;
    if (hasPortability) {
        ici.flags = VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR;
        ici.enabledExtensionCount = 1u;
        ici.ppEnabledExtensionNames = &portExt;
    }

    VkInstance inst = VK_NULL_HANDLE;
    if (pCreateInstance(&ici, NULL, &inst) != VK_SUCCESS || inst == VK_NULL_HANDLE) {
        dlclose(lib);
        return 0u;
    }

    VulkanShimDevice *st = (VulkanShimDevice*) calloc(1u, sizeof(VulkanShimDevice));
    if (st == NULL) {
        PFN_vkDestroyInstance pDi = (PFN_vkDestroyInstance) getInstProc(inst, "vkDestroyInstance");
        if (pDi != NULL) {
            pDi(inst, NULL);
        }
        dlclose(lib);
        return 0u;
    }

    (*st).loaderLib = lib;
    (*st).pGetInstanceProcAddr = getInstProc;
    (*st).instance = inst;
    (*st).pDestroyInstance = (PFN_vkDestroyInstance) getInstProc(inst, "vkDestroyInstance");
    (*st).pGetDeviceProcAddr = (PFN_vkGetDeviceProcAddr) getInstProc(inst, "vkGetDeviceProcAddr");
    (*st).pEnumeratePhysicalDevices = (PFN_vkEnumeratePhysicalDevices) getInstProc(inst, "vkEnumeratePhysicalDevices");
    (*st).pGetPhysicalDeviceProperties = (PFN_vkGetPhysicalDeviceProperties) getInstProc(inst, "vkGetPhysicalDeviceProperties");
    (*st).pGetPhysicalDeviceQueueFamilyProperties =
        (PFN_vkGetPhysicalDeviceQueueFamilyProperties) getInstProc(inst, "vkGetPhysicalDeviceQueueFamilyProperties");
    (*st).pGetPhysicalDeviceMemoryProperties =
        (PFN_vkGetPhysicalDeviceMemoryProperties) getInstProc(inst, "vkGetPhysicalDeviceMemoryProperties");
    (*st).pCreateDevice = (PFN_vkCreateDevice) getInstProc(inst, "vkCreateDevice");

    if ((*st).pEnumeratePhysicalDevices == NULL || (*st).pCreateDevice == NULL || (*st).pGetDeviceProcAddr == NULL) {
        vulkan_device_destroy((u64) (uintptr_t) st);
        return 0u;
    }

    u32 physCount = 0u;
    if ((*st).pEnumeratePhysicalDevices(inst, &physCount, NULL) != VK_SUCCESS || physCount == 0u) {
        vulkan_device_destroy((u64) (uintptr_t) st);
        return 0u;
    }

    VkPhysicalDevice physList[8];
    u32 take = physCount < 8u ? physCount : 8u;
    if ((*st).pEnumeratePhysicalDevices(inst, &take, physList) != VK_SUCCESS || take == 0u) {
        vulkan_device_destroy((u64) (uintptr_t) st);
        return 0u;
    }

    (*st).physDev = physList[0];
    VkPhysicalDeviceProperties props;
    memset(&props, 0, sizeof(props));
    (*st).pGetPhysicalDeviceProperties((*st).physDev, &props);
    strncpy((*st).nameBuf, props.deviceName, sizeof((*st).nameBuf) - 1u);
    (*st).nameBuf[sizeof((*st).nameBuf) - 1u] = '\0';
    (*st).maxBufferBytes = (u64) props.limits.maxStorageBufferRange;
    if ((*st).maxBufferBytes == 0u) {
        (*st).maxBufferBytes = 268435456ULL;
    }
    (*st).unifiedMemory = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU);
    (*st).pGetPhysicalDeviceMemoryProperties((*st).physDev, &(*st).memProps);

    u32 qfCount = 0u;
    (*st).pGetPhysicalDeviceQueueFamilyProperties((*st).physDev, &qfCount, NULL);
    if (qfCount == 0u) {
        vulkan_device_destroy((u64) (uintptr_t) st);
        return 0u;
    }
    VkQueueFamilyProperties qfProps[16];
    u32 qfTake = qfCount < 16u ? qfCount : 16u;
    (*st).pGetPhysicalDeviceQueueFamilyProperties((*st).physDev, &qfTake, qfProps);

    u32 computeFamily = 0xFFFFFFFFu;
    for (u32 i = 0u; i < qfTake; i = i + 1u) {
        if ((qfProps[i].queueFlags & VK_QUEUE_COMPUTE_BIT) != 0u) {
            computeFamily = i;
            break;
        }
    }
    if (computeFamily == 0xFFFFFFFFu) {
        vulkan_device_destroy((u64) (uintptr_t) st);
        return 0u;
    }
    (*st).computeQueueFamily = computeFamily;

    f32 prio = 1.0f;
    VkDeviceQueueCreateInfo qci;
    memset(&qci, 0, sizeof(qci));
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = computeFamily;
    qci.queueCount = 1u;
    qci.pQueuePriorities = &prio;

    VkDeviceCreateInfo dci;
    memset(&dci, 0, sizeof(dci));
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1u;
    dci.pQueueCreateInfos = &qci;

    if ((*st).pCreateDevice((*st).physDev, &dci, NULL, &(*st).device) != VK_SUCCESS || (*st).device == VK_NULL_HANDLE) {
        vulkan_device_destroy((u64) (uintptr_t) st);
        return 0u;
    }

    PFN_vkGetDeviceProcAddr gdp = (*st).pGetDeviceProcAddr;
    VkDevice dev = (*st).device;
    (*st).pDestroyDevice = (PFN_vkDestroyDevice) gdp(dev, "vkDestroyDevice");
    (*st).pGetDeviceQueue = (PFN_vkGetDeviceQueue) gdp(dev, "vkGetDeviceQueue");
    (*st).pDeviceWaitIdle = (PFN_vkDeviceWaitIdle) gdp(dev, "vkDeviceWaitIdle");
    (*st).pQueueSubmit = (PFN_vkQueueSubmit) gdp(dev, "vkQueueSubmit");
    (*st).pQueueWaitIdle = (PFN_vkQueueWaitIdle) gdp(dev, "vkQueueWaitIdle");
    (*st).pCreateCommandPool = (PFN_vkCreateCommandPool) gdp(dev, "vkCreateCommandPool");
    (*st).pDestroyCommandPool = (PFN_vkDestroyCommandPool) gdp(dev, "vkDestroyCommandPool");
    (*st).pAllocateCommandBuffers = (PFN_vkAllocateCommandBuffers) gdp(dev, "vkAllocateCommandBuffers");
    (*st).pFreeCommandBuffers = (PFN_vkFreeCommandBuffers) gdp(dev, "vkFreeCommandBuffers");
    (*st).pBeginCommandBuffer = (PFN_vkBeginCommandBuffer) gdp(dev, "vkBeginCommandBuffer");
    (*st).pEndCommandBuffer = (PFN_vkEndCommandBuffer) gdp(dev, "vkEndCommandBuffer");
    (*st).pCmdBindPipeline = (PFN_vkCmdBindPipeline) gdp(dev, "vkCmdBindPipeline");
    (*st).pCmdBindDescriptorSets = (PFN_vkCmdBindDescriptorSets) gdp(dev, "vkCmdBindDescriptorSets");
    (*st).pCmdDispatch = (PFN_vkCmdDispatch) gdp(dev, "vkCmdDispatch");
    (*st).pCreateBuffer = (PFN_vkCreateBuffer) gdp(dev, "vkCreateBuffer");
    (*st).pDestroyBuffer = (PFN_vkDestroyBuffer) gdp(dev, "vkDestroyBuffer");
    (*st).pGetBufferMemoryRequirements = (PFN_vkGetBufferMemoryRequirements) gdp(dev, "vkGetBufferMemoryRequirements");
    (*st).pAllocateMemory = (PFN_vkAllocateMemory) gdp(dev, "vkAllocateMemory");
    (*st).pFreeMemory = (PFN_vkFreeMemory) gdp(dev, "vkFreeMemory");
    (*st).pBindBufferMemory = (PFN_vkBindBufferMemory) gdp(dev, "vkBindBufferMemory");
    (*st).pMapMemory = (PFN_vkMapMemory) gdp(dev, "vkMapMemory");
    (*st).pUnmapMemory = (PFN_vkUnmapMemory) gdp(dev, "vkUnmapMemory");
    (*st).pCreateShaderModule = (PFN_vkCreateShaderModule) gdp(dev, "vkCreateShaderModule");
    (*st).pDestroyShaderModule = (PFN_vkDestroyShaderModule) gdp(dev, "vkDestroyShaderModule");
    (*st).pCreateDescriptorSetLayout = (PFN_vkCreateDescriptorSetLayout) gdp(dev, "vkCreateDescriptorSetLayout");
    (*st).pDestroyDescriptorSetLayout = (PFN_vkDestroyDescriptorSetLayout) gdp(dev, "vkDestroyDescriptorSetLayout");
    (*st).pCreatePipelineLayout = (PFN_vkCreatePipelineLayout) gdp(dev, "vkCreatePipelineLayout");
    (*st).pDestroyPipelineLayout = (PFN_vkDestroyPipelineLayout) gdp(dev, "vkDestroyPipelineLayout");
    (*st).pCreateComputePipelines = (PFN_vkCreateComputePipelines) gdp(dev, "vkCreateComputePipelines");
    (*st).pDestroyPipeline = (PFN_vkDestroyPipeline) gdp(dev, "vkDestroyPipeline");
    (*st).pCreateDescriptorPool = (PFN_vkCreateDescriptorPool) gdp(dev, "vkCreateDescriptorPool");
    (*st).pDestroyDescriptorPool = (PFN_vkDestroyDescriptorPool) gdp(dev, "vkDestroyDescriptorPool");
    (*st).pAllocateDescriptorSets = (PFN_vkAllocateDescriptorSets) gdp(dev, "vkAllocateDescriptorSets");
    (*st).pUpdateDescriptorSets = (PFN_vkUpdateDescriptorSets) gdp(dev, "vkUpdateDescriptorSets");

    (*st).pGetDeviceQueue(dev, computeFamily, 0u, &(*st).computeQueue);

    VkCommandPoolCreateInfo cpci;
    memset(&cpci, 0, sizeof(cpci));
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    cpci.queueFamilyIndex = computeFamily;
    if ((*st).pCreateCommandPool(dev, &cpci, NULL, &(*st).cmdPool) != VK_SUCCESS) {
        vulkan_device_destroy((u64) (uintptr_t) st);
        return 0u;
    }

    if (!VulkanShim_createRawBuffer(st, 16u, &(*st).dummyBuffer, &(*st).dummyMemory, NULL)) {
        vulkan_device_destroy((u64) (uintptr_t) st);
        return 0u;
    }

    return (u64) (uintptr_t) st;
}

fn vulkan_device_destroy(u64 devHandle)
{
    if (devHandle == 0u) {
        return;
    }
    VulkanShimDevice *st = (VulkanShimDevice*) (uintptr_t) devHandle;
    if ((*st).device != VK_NULL_HANDLE) {
        if ((*st).pDeviceWaitIdle != NULL) {
            (*st).pDeviceWaitIdle((*st).device);
        }
        if ((*st).dummyBuffer != VK_NULL_HANDLE && (*st).pDestroyBuffer != NULL) {
            (*st).pDestroyBuffer((*st).device, (*st).dummyBuffer, NULL);
        }
        if ((*st).dummyMemory != VK_NULL_HANDLE && (*st).pFreeMemory != NULL) {
            (*st).pFreeMemory((*st).device, (*st).dummyMemory, NULL);
        }
        if ((*st).cmdPool != VK_NULL_HANDLE && (*st).pDestroyCommandPool != NULL) {
            (*st).pDestroyCommandPool((*st).device, (*st).cmdPool, NULL);
        }
        if ((*st).pDestroyDevice != NULL) {
            (*st).pDestroyDevice((*st).device, NULL);
        }
        (*st).device = VK_NULL_HANDLE;
    }
    if ((*st).instance != VK_NULL_HANDLE && (*st).pDestroyInstance != NULL) {
        (*st).pDestroyInstance((*st).instance, NULL);
        (*st).instance = VK_NULL_HANDLE;
    }
    if ((*st).loaderLib != NULL) {
        dlclose((*st).loaderLib);
        (*st).loaderLib = NULL;
    }
    free(st);
}

string vulkan_device_name(u64 devHandle)
{
    if (devHandle == 0u) {
        return VEX_STR_LIT("none");
    }
    VulkanShimDevice *st = (VulkanShimDevice*) (uintptr_t) devHandle;
    return vex_str_from_cstr((*st).nameBuf);
}

u64 vulkan_device_max_buffer_bytes(u64 devHandle)
{
    if (devHandle == 0u) {
        return 0u;
    }
    VulkanShimDevice *st = (VulkanShimDevice*) (uintptr_t) devHandle;
    return (*st).maxBufferBytes;
}

bool vulkan_device_has_unified_memory(u64 devHandle)
{
    if (devHandle == 0u) {
        return false;
    }
    VulkanShimDevice *st = (VulkanShimDevice*) (uintptr_t) devHandle;
    return (*st).unifiedMemory;
}

bool vulkan_device_wait_idle(u64 devHandle)
{
    if (devHandle == 0u) {
        return false;
    }
    VulkanShimDevice *st = (VulkanShimDevice*) (uintptr_t) devHandle;
    if ((*st).device == VK_NULL_HANDLE || (*st).pDeviceWaitIdle == NULL) {
        return false;
    }
    return (*st).pDeviceWaitIdle((*st).device) == VK_SUCCESS;
}

u64 vulkan_buffer_alloc(u64 devHandle, bytes sizeBytes)
{
    if (devHandle == 0u || sizeBytes == 0u) {
        return 0u;
    }
    VulkanShimDevice *dev = (VulkanShimDevice*) (uintptr_t) devHandle;
    VkBuffer buf = VK_NULL_HANDLE;
    VkDeviceMemory mem = VK_NULL_HANDLE;
    u8 *mapped = NULL;
    if (!VulkanShim_createRawBuffer(dev, sizeBytes, &buf, &mem, &mapped)) {
        return 0u;
    }
    VulkanShimBuffer *st = (VulkanShimBuffer*) calloc(1u, sizeof(VulkanShimBuffer));
    if (st == NULL) {
        (*dev).pUnmapMemory((*dev).device, mem);
        (*dev).pFreeMemory((*dev).device, mem, NULL);
        (*dev).pDestroyBuffer((*dev).device, buf, NULL);
        return 0u;
    }
    (*st).dev = dev;
    (*st).buffer = buf;
    (*st).memory = mem;
    (*st).mapped = mapped;
    (*st).sizeBytes = sizeBytes;
    return (u64) (uintptr_t) st;
}

fn vulkan_buffer_free(u64 bufHandle)
{
    if (bufHandle == 0u) {
        return;
    }
    VulkanShimBuffer *st = (VulkanShimBuffer*) (uintptr_t) bufHandle;
    VulkanShimDevice *dev = (*st).dev;
    if (dev != NULL && (*dev).device != VK_NULL_HANDLE) {
        if ((*st).mapped != NULL) {
            (*dev).pUnmapMemory((*dev).device, (*st).memory);
            (*st).mapped = NULL;
        }
        if ((*st).buffer != VK_NULL_HANDLE) {
            (*dev).pDestroyBuffer((*dev).device, (*st).buffer, NULL);
        }
        if ((*st).memory != VK_NULL_HANDLE) {
            (*dev).pFreeMemory((*dev).device, (*st).memory, NULL);
        }
    }
    free(st);
}

bytes vulkan_buffer_size(u64 bufHandle)
{
    if (bufHandle == 0u) {
        return 0u;
    }
    VulkanShimBuffer *st = (VulkanShimBuffer*) (uintptr_t) bufHandle;
    return (*st).sizeBytes;
}

bool vulkan_buffer_write(u64 bufHandle, bytes dstOffset, VexSlice_u8 src, bytes srcOffset, bytes len)
{
    if (bufHandle == 0u || src.ptr == NULL) {
        return false;
    }
    if (len == 0u) {
        return true;
    }
    VulkanShimBuffer *st = (VulkanShimBuffer*) (uintptr_t) bufHandle;
    if ((*st).mapped == NULL || dstOffset > (*st).sizeBytes || len > (*st).sizeBytes - dstOffset) {
        return false;
    }
    if (srcOffset > src.len || len > src.len - srcOffset) {
        return false;
    }
    memcpy((*st).mapped + dstOffset, src.ptr + srcOffset, len);
    return true;
}

bool vulkan_buffer_read(u64 bufHandle, bytes srcOffset, VexSlice_u8 dst, bytes dstOffset, bytes len)
{
    if (bufHandle == 0u || dst.ptr == NULL) {
        return false;
    }
    if (len == 0u) {
        return true;
    }
    VulkanShimBuffer *st = (VulkanShimBuffer*) (uintptr_t) bufHandle;
    if ((*st).mapped == NULL || srcOffset > (*st).sizeBytes || len > (*st).sizeBytes - srcOffset) {
        return false;
    }
    if (dstOffset > dst.len || len > dst.len - dstOffset) {
        return false;
    }
    memcpy(dst.ptr + dstOffset, (*st).mapped + srcOffset, len);
    return true;
}

u64 vulkan_texture_alloc(u64 devHandle, u32 width, u32 height, u32 pixelFormat)
{
    if (devHandle == 0u || width == 0u || height == 0u) {
        return 0u;
    }
    bytes bpp = VulkanShim_bpp(pixelFormat);
    bytes total = (bytes) width * (bytes) height * bpp;
    u8 *mem = (u8*) calloc(1u, total);
    if (mem == NULL) {
        return 0u;
    }
    VulkanShimTexture *st = (VulkanShimTexture*) calloc(1u, sizeof(VulkanShimTexture));
    if (st == NULL) {
        free(mem);
        return 0u;
    }
    (*st).pixels = mem;
    (*st).width = width;
    (*st).height = height;
    (*st).pixelFormat = pixelFormat;
    (*st).bpp = bpp;
    return (u64) (uintptr_t) st;
}

fn vulkan_texture_free(u64 texHandle)
{
    if (texHandle == 0u) {
        return;
    }
    VulkanShimTexture *st = (VulkanShimTexture*) (uintptr_t) texHandle;
    if ((*st).pixels != NULL) {
        free((*st).pixels);
        (*st).pixels = NULL;
    }
    free(st);
}

bool vulkan_texture_upload(u64 texHandle, VexSlice_u8 pixels, bytes rowStrideBytes)
{
    if (texHandle == 0u || pixels.ptr == NULL || rowStrideBytes == 0u) {
        return false;
    }
    VulkanShimTexture *st = (VulkanShimTexture*) (uintptr_t) texHandle;
    bytes tightRow = (bytes) (*st).width * (*st).bpp;
    if (rowStrideBytes < tightRow || pixels.len < rowStrideBytes * (bytes) (*st).height) {
        return false;
    }
    for (u32 y = 0u; y < (*st).height; y = y + 1u) {
        memcpy((*st).pixels + (bytes) y * tightRow, pixels.ptr + (bytes) y * rowStrideBytes, tightRow);
    }
    return true;
}

bool vulkan_texture_readback(u64 texHandle, VexSlice_u8 outPixels, bytes rowStrideBytes)
{
    if (texHandle == 0u || outPixels.ptr == NULL || rowStrideBytes == 0u) {
        return false;
    }
    VulkanShimTexture *st = (VulkanShimTexture*) (uintptr_t) texHandle;
    bytes tightRow = (bytes) (*st).width * (*st).bpp;
    if (rowStrideBytes < tightRow || outPixels.len < rowStrideBytes * (bytes) (*st).height) {
        return false;
    }
    for (u32 y = 0u; y < (*st).height; y = y + 1u) {
        memcpy(outPixels.ptr + (bytes) y * rowStrideBytes, (*st).pixels + (bytes) y * tightRow, tightRow);
    }
    return true;
}

bool vulkan_texture_clear(u64 devHandle, u64 texHandle, u32 rgba)
{
    if (devHandle == 0u || texHandle == 0u) {
        return false;
    }
    VulkanShimTexture *st = (VulkanShimTexture*) (uintptr_t) texHandle;
    if ((*st).bpp != 4u) {
        return false;
    }
    u8 r = (u8) ((rgba >> 24) & 0xFFu);
    u8 g = (u8) ((rgba >> 16) & 0xFFu);
    u8 b = (u8) ((rgba >> 8) & 0xFFu);
    u8 a = (u8) (rgba & 0xFFu);
    bytes count = (bytes) (*st).width * (bytes) (*st).height;
    for (bytes i = 0u; i < count; i = i + 1u) {
        bytes o = i * 4u;
        (*st).pixels[o] = r;
        (*st).pixels[o + 1u] = g;
        (*st).pixels[o + 2u] = b;
        (*st).pixels[o + 3u] = a;
    }
    return true;
}

static u64 vulkan_compute_pipeline_create_from_words(VulkanShimDevice *dev, const u32 *words,
                                                     bytes byteLen, string entryName)
{
    if (dev == nullptr || words == nullptr || entryName.ptr == nullptr) {
        return 0u;
    }
    if (byteLen < 4u || (byteLen % 4u) != 0u) {
        return 0u;
    }
    if (words[0] != 0x07230203u) {
        return 0u;
    }

    VkShaderModuleCreateInfo smci;
    memset(&smci, 0, sizeof(smci));
    smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    smci.codeSize = byteLen;
    smci.pCode = words;

    VkShaderModule mod = VK_NULL_HANDLE;
    VkResult r = (*dev).pCreateShaderModule((*dev).device, &smci, NULL, &mod);
    if (r != VK_SUCCESS || mod == VK_NULL_HANDLE) {
        return 0u;
    }

    VkDescriptorSetLayoutBinding bindings[3];
    memset(bindings, 0, sizeof(bindings));
    for (u32 i = 0u; i < 3u; i = i + 1u) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        bindings[i].descriptorCount = 1u;
        bindings[i].stageFlags = VK_SHADER_STAGE_COMPUTE_BIT;
    }

    VkDescriptorSetLayoutCreateInfo dslci;
    memset(&dslci, 0, sizeof(dslci));
    dslci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dslci.bindingCount = 3u;
    dslci.pBindings = bindings;

    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    if ((*dev).pCreateDescriptorSetLayout((*dev).device, &dslci, NULL, &dsl) != VK_SUCCESS) {
        (*dev).pDestroyShaderModule((*dev).device, mod, NULL);
        return 0u;
    }

    VkPipelineLayoutCreateInfo plci;
    memset(&plci, 0, sizeof(plci));
    plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    plci.setLayoutCount = 1u;
    plci.pSetLayouts = &dsl;

    VkPipelineLayout pl = VK_NULL_HANDLE;
    if ((*dev).pCreatePipelineLayout((*dev).device, &plci, NULL, &pl) != VK_SUCCESS) {
        (*dev).pDestroyDescriptorSetLayout((*dev).device, dsl, NULL);
        (*dev).pDestroyShaderModule((*dev).device, mod, NULL);
        return 0u;
    }

    VkComputePipelineCreateInfo cpci;
    memset(&cpci, 0, sizeof(cpci));
    cpci.sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cpci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cpci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
    cpci.stage.module = mod;
    cpci.stage.pName = vex_str_cstr(vex_ctx_temp(), entryName);
    cpci.layout = pl;

    VkPipeline pipe = VK_NULL_HANDLE;
    if ((*dev).pCreateComputePipelines((*dev).device, VK_NULL_HANDLE, 1u, &cpci, NULL, &pipe) != VK_SUCCESS) {
        (*dev).pDestroyPipelineLayout((*dev).device, pl, NULL);
        (*dev).pDestroyDescriptorSetLayout((*dev).device, dsl, NULL);
        (*dev).pDestroyShaderModule((*dev).device, mod, NULL);
        return 0u;
    }

    VulkanShimCompute *st = (VulkanShimCompute*) calloc(1u, sizeof(VulkanShimCompute));
    if (st == NULL) {
        (*dev).pDestroyPipeline((*dev).device, pipe, NULL);
        (*dev).pDestroyPipelineLayout((*dev).device, pl, NULL);
        (*dev).pDestroyDescriptorSetLayout((*dev).device, dsl, NULL);
        (*dev).pDestroyShaderModule((*dev).device, mod, NULL);
        return 0u;
    }
    (*st).dev = dev;
    (*st).shaderModule = mod;
    (*st).descSetLayout = dsl;
    (*st).pipeLayout = pl;
    (*st).pipeline = pipe;
    return (u64) (uintptr_t) st;
}

u64 vulkan_compute_pipeline_create_bytes(u64 devHandle, const u32 *spvWords, bytes byteLen, string entryName)
{
    if (devHandle == 0u) {
        return 0u;
    }
    VulkanShimDevice *dev = (VulkanShimDevice*) (uintptr_t) devHandle;
    return vulkan_compute_pipeline_create_from_words(dev, spvWords, byteLen, entryName);
}

u64 vulkan_compute_pipeline_create(u64 devHandle, string spvPath, string entryName)
{
    if (devHandle == 0u || spvPath.ptr == NULL || entryName.ptr == NULL) {
        return 0u;
    }
    VulkanShimDevice *dev = (VulkanShimDevice*) (uintptr_t) devHandle;
    FILE *f = fopen(vex_str_cstr(vex_ctx_temp(), spvPath), "rb");
    if (f == NULL) {
        return 0u;
    }
    (void) fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    (void) fseek(f, 0, SEEK_SET);
    if (sz <= 0 || (sz % 4) != 0) {
        fclose(f);
        return 0u;
    }
    u32 *code = (u32*) malloc((bytes) sz);
    if (code == NULL) {
        fclose(f);
        return 0u;
    }
    bytes got = fread(code, 1u, (bytes) sz, f);
    fclose(f);
    if (got != (bytes) sz) {
        free(code);
        return 0u;
    }
    u64 handle = vulkan_compute_pipeline_create_from_words(dev, code, (bytes) sz, entryName);
    free(code);
    return handle;
}

fn vulkan_compute_pipeline_destroy(u64 pipeHandle)
{
    if (pipeHandle == 0u) {
        return;
    }
    VulkanShimCompute *st = (VulkanShimCompute*) (uintptr_t) pipeHandle;
    VulkanShimDevice *dev = (*st).dev;
    if (dev != NULL && (*dev).device != VK_NULL_HANDLE) {
        if ((*st).pipeline != VK_NULL_HANDLE) {
            (*dev).pDestroyPipeline((*dev).device, (*st).pipeline, NULL);
        }
        if ((*st).pipeLayout != VK_NULL_HANDLE) {
            (*dev).pDestroyPipelineLayout((*dev).device, (*st).pipeLayout, NULL);
        }
        if ((*st).descSetLayout != VK_NULL_HANDLE) {
            (*dev).pDestroyDescriptorSetLayout((*dev).device, (*st).descSetLayout, NULL);
        }
        if ((*st).shaderModule != VK_NULL_HANDLE) {
            (*dev).pDestroyShaderModule((*dev).device, (*st).shaderModule, NULL);
        }
    }
    free(st);
}

bool vulkan_compute_dispatch_1d(u64 devHandle, u64 pipeHandle, u64 buf0, u64 buf1, u64 buf2, u32 threads)
{
    if (devHandle == 0u || pipeHandle == 0u || threads == 0u) {
        return false;
    }
    VulkanShimDevice *dev = (VulkanShimDevice*) (uintptr_t) devHandle;
    VulkanShimCompute *comp = (VulkanShimCompute*) (uintptr_t) pipeHandle;

    VkDescriptorPoolSize poolSize;
    memset(&poolSize, 0, sizeof(poolSize));
    poolSize.type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    poolSize.descriptorCount = 3u;

    VkDescriptorPoolCreateInfo dpci;
    memset(&dpci, 0, sizeof(dpci));
    dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dpci.maxSets = 1u;
    dpci.poolSizeCount = 1u;
    dpci.pPoolSizes = &poolSize;

    VkDescriptorPool dpool = VK_NULL_HANDLE;
    if ((*dev).pCreateDescriptorPool((*dev).device, &dpci, NULL, &dpool) != VK_SUCCESS) {
        return false;
    }

    VkDescriptorSetAllocateInfo dsai;
    memset(&dsai, 0, sizeof(dsai));
    dsai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    dsai.descriptorPool = dpool;
    dsai.descriptorSetCount = 1u;
    dsai.pSetLayouts = &(*comp).descSetLayout;

    VkDescriptorSet dset = VK_NULL_HANDLE;
    if ((*dev).pAllocateDescriptorSets((*dev).device, &dsai, &dset) != VK_SUCCESS) {
        (*dev).pDestroyDescriptorPool((*dev).device, dpool, NULL);
        return false;
    }

    u64 handles[3] = { buf0, buf1, buf2 };
    VkDescriptorBufferInfo dbis[3];
    VkWriteDescriptorSet writes[3];
    memset(dbis, 0, sizeof(dbis));
    memset(writes, 0, sizeof(writes));
    for (u32 i = 0u; i < 3u; i = i + 1u) {
        if (handles[i] != 0u) {
            VulkanShimBuffer *b = (VulkanShimBuffer*) (uintptr_t) handles[i];
            dbis[i].buffer = (*b).buffer;
            dbis[i].offset = 0u;
            dbis[i].range = (VkDeviceSize) (*b).sizeBytes;
        } else {
            dbis[i].buffer = (*dev).dummyBuffer;
            dbis[i].offset = 0u;
            dbis[i].range = 16u;
        }
        writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet = dset;
        writes[i].dstBinding = i;
        writes[i].descriptorCount = 1u;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].pBufferInfo = &dbis[i];
    }
    (*dev).pUpdateDescriptorSets((*dev).device, 3u, writes, 0u, NULL);

    VkCommandBufferAllocateInfo cbai;
    memset(&cbai, 0, sizeof(cbai));
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = (*dev).cmdPool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1u;

    VkCommandBuffer cb = VK_NULL_HANDLE;
    if ((*dev).pAllocateCommandBuffers((*dev).device, &cbai, &cb) != VK_SUCCESS) {
        (*dev).pDestroyDescriptorPool((*dev).device, dpool, NULL);
        return false;
    }

    VkCommandBufferBeginInfo cbbi;
    memset(&cbbi, 0, sizeof(cbbi));
    cbbi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    cbbi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

    bool ok = false;
    if ((*dev).pBeginCommandBuffer(cb, &cbbi) == VK_SUCCESS) {
        (*dev).pCmdBindPipeline(cb, VK_PIPELINE_BIND_POINT_COMPUTE, (*comp).pipeline);
        (*dev).pCmdBindDescriptorSets(cb, VK_PIPELINE_BIND_POINT_COMPUTE, (*comp).pipeLayout,
                                      0u, 1u, &dset, 0u, NULL);
        u32 groups = (threads + 63u) / 64u;
        (*dev).pCmdDispatch(cb, groups, 1u, 1u);
        if ((*dev).pEndCommandBuffer(cb) == VK_SUCCESS) {
            VkSubmitInfo si;
            memset(&si, 0, sizeof(si));
            si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
            si.commandBufferCount = 1u;
            si.pCommandBuffers = &cb;
            if ((*dev).pQueueSubmit((*dev).computeQueue, 1u, &si, VK_NULL_HANDLE) == VK_SUCCESS) {
                ok = ((*dev).pQueueWaitIdle((*dev).computeQueue) == VK_SUCCESS);
            }
        }
    }

    (*dev).pFreeCommandBuffers((*dev).device, (*dev).cmdPool, 1u, &cb);
    (*dev).pDestroyDescriptorPool((*dev).device, dpool, NULL);
    return ok;
}

#else

bool vulkan_is_available(void) { return false; }
u64 vulkan_device_create(void) { return 0u; }
fn vulkan_device_destroy(u64 devHandle) { (void) devHandle; }
string vulkan_device_name(u64 devHandle) { (void) devHandle; return VEX_STR_LIT("none"); }
u64 vulkan_device_max_buffer_bytes(u64 devHandle) { (void) devHandle; return 0u; }
bool vulkan_device_has_unified_memory(u64 devHandle) { (void) devHandle; return false; }
bool vulkan_device_wait_idle(u64 devHandle) { (void) devHandle; return false; }
u64 vulkan_buffer_alloc(u64 devHandle, bytes sizeBytes) { (void) devHandle; (void) sizeBytes; return 0u; }
fn vulkan_buffer_free(u64 bufHandle) { (void) bufHandle; }
bytes vulkan_buffer_size(u64 bufHandle) { (void) bufHandle; return 0u; }
bool vulkan_buffer_write(u64 bufHandle, bytes dstOffset, VexSlice_u8 src, bytes srcOffset, bytes len) { (void) bufHandle; (void) dstOffset; (void) src; (void) srcOffset; (void) len; return false; }
bool vulkan_buffer_read(u64 bufHandle, bytes srcOffset, VexSlice_u8 dst, bytes dstOffset, bytes len) { (void) bufHandle; (void) srcOffset; (void) dst; (void) dstOffset; (void) len; return false; }
u64 vulkan_texture_alloc(u64 devHandle, u32 width, u32 height, u32 pixelFormat) { (void) devHandle; (void) width; (void) height; (void) pixelFormat; return 0u; }
fn vulkan_texture_free(u64 texHandle) { (void) texHandle; }
bool vulkan_texture_upload(u64 texHandle, VexSlice_u8 pixels, bytes rowStrideBytes) { (void) texHandle; (void) pixels; (void) rowStrideBytes; return false; }
bool vulkan_texture_readback(u64 texHandle, VexSlice_u8 outPixels, bytes rowStrideBytes) { (void) texHandle; (void) outPixels; (void) rowStrideBytes; return false; }
bool vulkan_texture_clear(u64 devHandle, u64 texHandle, u32 rgba) { (void) devHandle; (void) texHandle; (void) rgba; return false; }
u64 vulkan_compute_pipeline_create(u64 devHandle, string spvPath, string entryName) { (void) devHandle; (void) spvPath; (void) entryName; return 0u; }
u64 vulkan_compute_pipeline_create_bytes(u64 devHandle, const u32 *spvWords, bytes byteLen, string entryName) { (void) devHandle; (void) spvWords; (void) byteLen; (void) entryName; return 0u; }
fn vulkan_compute_pipeline_destroy(u64 pipeHandle) { (void) pipeHandle; }
bool vulkan_compute_dispatch_1d(u64 devHandle, u64 pipeHandle, u64 buf0, u64 buf1, u64 buf2, u32 threads) { (void) devHandle; (void) pipeHandle; (void) buf0; (void) buf1; (void) buf2; (void) threads; return false; }

#endif

#define VEX_VK_BINDLESS_MAX_SLOTS 4096u
#define VEX_VK_BINDLESS_RETIRE_FRAMES 3u
#define VEX_VK_BINDLESS_RETIRE_CAP 256u

/**
 * Internal Vulkan backing storage wrapping a host-coherent Vulkan storage buffer
 * (when Vulkan is available) or a 16-byte-aligned CPU fallback.
 */
typedef struct VulkanShimBacking {
    u64 vkBufHandle;
    u8 *cpuFallback;
    u32 width;
    u32 height;
    u32 strideBytes;
    u32 bytesPerPixel;
} VulkanShimBacking;

/**
 * Internal Vulkan bindless texture slot payload.
 */
typedef struct VulkanBindlessEntry {
    u64 vkBufHandle;
    u8 *cpuPixels;
    u32 width;
    u32 height;
    u32 pixelFormat;
    bool ownedBuf;
} VulkanBindlessEntry;

/**
 * Runtime-owned Vulkan bindless texture table with dummy white slot 0, free-list,
 * and 3-frame deferred GPU retirement ring.
 */
typedef struct VulkanBindlessTable {
    bool initialized;
    u64 device;
    u64 tableBufHandle;
    u64 resourceIds[VEX_VK_BINDLESS_MAX_SLOTS];
    bool occupied[VEX_VK_BINDLESS_MAX_SLOTS];
    VulkanBindlessEntry entries[VEX_VK_BINDLESS_MAX_SLOTS];
    u32 freeStack[VEX_VK_BINDLESS_MAX_SLOTS];
    u32 freeTop;
    u32 nextFresh;
    u32 activeCount;
    u64 genCounter;
    u64 frameIndex;
    VulkanBindlessEntry retireRing[VEX_VK_BINDLESS_RETIRE_FRAMES][VEX_VK_BINDLESS_RETIRE_CAP];
    u32 retireCounts[VEX_VK_BINDLESS_RETIRE_FRAMES];
} VulkanBindlessTable;

static VulkanBindlessTable g_vex_vk_bindless;
static atomic_flag g_vex_vk_bindless_lock = ATOMIC_FLAG_INIT;

static u32 VulkanShim_align16(u32 n)
{
    return (n + 15u) & ~15u;
}

static fn VulkanBindless_lock(void)
{
    while (atomic_flag_test_and_set_explicit(&g_vex_vk_bindless_lock, memory_order_acquire)) {
    }
}

static fn VulkanBindless_unlock(void)
{
    atomic_flag_clear_explicit(&g_vex_vk_bindless_lock, memory_order_release);
}

static fn VulkanBindless_freeEntry(VulkanBindlessEntry *entry)
{
    if (entry == NULL) {
        return;
    }
    if ((*entry).ownedBuf && (*entry).vkBufHandle != 0u) {
        vulkan_buffer_free((*entry).vkBufHandle);
    }
    if ((*entry).cpuPixels != NULL) {
        free((*entry).cpuPixels);
    }
    memset(entry, 0, sizeof(VulkanBindlessEntry));
}

static fn VulkanBindless_writeSlotId(u32 slot, u64 resId)
{
    g_vex_vk_bindless.resourceIds[slot] = resId;
    if (g_vex_vk_bindless.tableBufHandle != 0u) {
        VexSlice_u8 slice = { (u8*) &resId, sizeof(u64) };
        (void) vulkan_buffer_write(g_vex_vk_bindless.tableBufHandle, ((bytes) slot) * sizeof(u64), slice, 0u, sizeof(u64));
    }
}

static fn VulkanBindless_ensureInit(void)
{
    if (g_vex_vk_bindless.initialized) {
        return;
    }
    memset(&g_vex_vk_bindless, 0, sizeof(g_vex_vk_bindless));
    g_vex_vk_bindless.initialized = true;
    g_vex_vk_bindless.nextFresh = 1u;
    g_vex_vk_bindless.genCounter = 1u;
    g_vex_vk_bindless.occupied[0] = true;
    u64 dummyId = 0x564B000000000001ULL;
    u64 dev = vulkan_device_create();
    g_vex_vk_bindless.device = dev;
    if (dev != 0u) {
        g_vex_vk_bindless.tableBufHandle = vulkan_buffer_alloc(dev, ((bytes) VEX_VK_BINDLESS_MAX_SLOTS) * sizeof(u64));
        u64 whiteBuf = vulkan_buffer_alloc(dev, 4u);
        if (whiteBuf != 0u) {
            u8 whitePx[4] = { 255u, 255u, 255u, 255u };
            VexSlice_u8 whiteSlice = { whitePx, 4u };
            (void) vulkan_buffer_write(whiteBuf, 0u, whiteSlice, 0u, 4u);
            g_vex_vk_bindless.entries[0].vkBufHandle = whiteBuf;
            g_vex_vk_bindless.entries[0].width = 1u;
            g_vex_vk_bindless.entries[0].height = 1u;
            g_vex_vk_bindless.entries[0].ownedBuf = true;
        }
    }
    for (u32 i = 0u; i < VEX_VK_BINDLESS_MAX_SLOTS; i = i + 1u) {
        VulkanBindless_writeSlotId(i, dummyId);
    }
}

static u32 VulkanBindless_allocSlot(void)
{
    if (g_vex_vk_bindless.freeTop > 0u) {
        g_vex_vk_bindless.freeTop = g_vex_vk_bindless.freeTop - 1u;
        u32 slot = g_vex_vk_bindless.freeStack[g_vex_vk_bindless.freeTop];
        g_vex_vk_bindless.occupied[slot] = true;
        g_vex_vk_bindless.activeCount = g_vex_vk_bindless.activeCount + 1u;
        return slot;
    }
    if (g_vex_vk_bindless.nextFresh >= VEX_VK_BINDLESS_MAX_SLOTS) {
        return 0u;
    }
    u32 slot = g_vex_vk_bindless.nextFresh;
    g_vex_vk_bindless.nextFresh = g_vex_vk_bindless.nextFresh + 1u;
    g_vex_vk_bindless.occupied[slot] = true;
    g_vex_vk_bindless.activeCount = g_vex_vk_bindless.activeCount + 1u;
    return slot;
}

static fn VulkanBindless_retireEntry(VulkanBindlessEntry entry)
{
    if (!entry.ownedBuf && entry.cpuPixels == NULL) {
        return;
    }
    u32 bucket = (u32) (g_vex_vk_bindless.frameIndex % VEX_VK_BINDLESS_RETIRE_FRAMES);
    u32 cnt = g_vex_vk_bindless.retireCounts[bucket];
    if (cnt < VEX_VK_BINDLESS_RETIRE_CAP) {
        g_vex_vk_bindless.retireRing[bucket][cnt] = entry;
        g_vex_vk_bindless.retireCounts[bucket] = cnt + 1u;
    } else {
        VulkanBindless_freeEntry(&entry);
    }
}

static bool VulkanBindless_createRgbaEntry(VexSlice_u8 pixels, u32 width, u32 height,
                                           bytes rowStrideBytes, u32 pixelFormat,
                                           VulkanBindlessEntry *outEntry)
{
    memset(outEntry, 0, sizeof(VulkanBindlessEntry));
    bytes total = rowStrideBytes * ((bytes) height);
    (*outEntry).width = width;
    (*outEntry).height = height;
    (*outEntry).pixelFormat = pixelFormat;
    if (g_vex_vk_bindless.device != 0u) {
        u64 buf = vulkan_buffer_alloc(g_vex_vk_bindless.device, total);
        if (buf == 0u) {
            return false;
        }
        if (!vulkan_buffer_write(buf, 0u, pixels, 0u, total)) {
            vulkan_buffer_free(buf);
            return false;
        }
        (*outEntry).vkBufHandle = buf;
        (*outEntry).ownedBuf = true;
        return true;
    }
    u8 *copy = (u8*) malloc(total);
    if (copy == NULL) {
        return false;
    }
    memcpy(copy, pixels.ptr, total);
    (*outEntry).cpuPixels = copy;
    return true;
}

static bool VulkanBindless_createBackingEntry(u64 backingHandle, u32 width, u32 height,
                                              u32 pixelFormat, VulkanBindlessEntry *outEntry)
{
    memset(outEntry, 0, sizeof(VulkanBindlessEntry));
    VulkanShimBacking *bk = (VulkanShimBacking*) (uintptr_t) backingHandle;
    (*outEntry).width = width;
    (*outEntry).height = height;
    (*outEntry).pixelFormat = pixelFormat;
    if ((*bk).vkBufHandle != 0u) {
        (*outEntry).vkBufHandle = (*bk).vkBufHandle;
        (*outEntry).ownedBuf = false;
        return true;
    }
    return true;
}

u64 vulkan_backing_create(u32 width, u32 height, u32 bytesPerPixel)
{
    if (width == 0u || height == 0u || bytesPerPixel == 0u) {
        return 0u;
    }
    u32 stride = VulkanShim_align16(width * bytesPerPixel);
    bytes allocSize = ((bytes) stride) * ((bytes) height);
    VulkanShimBacking *st = (VulkanShimBacking*) calloc(1u, sizeof(VulkanShimBacking));
    if (st == NULL) {
        return 0u;
    }
    (*st).width = width;
    (*st).height = height;
    (*st).strideBytes = stride;
    (*st).bytesPerPixel = bytesPerPixel;
    VulkanBindless_lock();
    VulkanBindless_ensureInit();
    u64 dev = g_vex_vk_bindless.device;
    VulkanBindless_unlock();
    if (dev != 0u) {
        u64 vkBuf = vulkan_buffer_alloc(dev, allocSize);
        if (vkBuf != 0u) {
            (*st).vkBufHandle = vkBuf;
            return (u64) (uintptr_t) st;
        }
    }
    (*st).cpuFallback = (u8*) calloc(1u, allocSize);
    if ((*st).cpuFallback == NULL) {
        free(st);
        return 0u;
    }
    return (u64) (uintptr_t) st;
}

u32 vulkan_backing_stride(u64 backingHandle)
{
    if (backingHandle == 0u) {
        return 0u;
    }
    VulkanShimBacking *st = (VulkanShimBacking*) (uintptr_t) backingHandle;
    return (*st).strideBytes;
}

bool vulkan_backing_upload_rgba(u64 backingHandle, VexSlice_u8 pixels, bytes rowStrideBytes)
{
    if (backingHandle == 0u || pixels.ptr == NULL || rowStrideBytes == 0u) {
        return false;
    }
    VulkanShimBacking *st = (VulkanShimBacking*) (uintptr_t) backingHandle;
    bytes rowBytes = ((bytes) (*st).width) * ((bytes) (*st).bytesPerPixel);
    if (rowStrideBytes < rowBytes || pixels.len < rowStrideBytes * ((bytes) (*st).height)) {
        return false;
    }
    if ((*st).vkBufHandle != 0u) {
        for (u32 y = 0u; y < (*st).height; y = y + 1u) {
            if (!vulkan_buffer_write((*st).vkBufHandle,
                                     ((bytes) y) * ((bytes) (*st).strideBytes),
                                     pixels,
                                     ((bytes) y) * rowStrideBytes,
                                     rowBytes)) {
                return false;
            }
        }
        return true;
    }
    if ((*st).cpuFallback == NULL) {
        return false;
    }
    for (u32 y = 0u; y < (*st).height; y = y + 1u) {
        memcpy((*st).cpuFallback + (((bytes) y) * ((bytes) (*st).strideBytes)),
               pixels.ptr + (((bytes) y) * rowStrideBytes),
               rowBytes);
    }
    return true;
}

bool vulkan_backing_read_rgba(u64 backingHandle, VexSlice_u8 outPixels, bytes rowStrideBytes)
{
    if (backingHandle == 0u || outPixels.ptr == NULL || rowStrideBytes == 0u) {
        return false;
    }
    VulkanShimBacking *st = (VulkanShimBacking*) (uintptr_t) backingHandle;
    bytes rowBytes = ((bytes) (*st).width) * ((bytes) (*st).bytesPerPixel);
    if (rowStrideBytes < rowBytes || outPixels.len < rowStrideBytes * ((bytes) (*st).height)) {
        return false;
    }
    if ((*st).vkBufHandle != 0u) {
        for (u32 y = 0u; y < (*st).height; y = y + 1u) {
            if (!vulkan_buffer_read((*st).vkBufHandle,
                                    ((bytes) y) * ((bytes) (*st).strideBytes),
                                    outPixels,
                                    ((bytes) y) * rowStrideBytes,
                                    rowBytes)) {
                return false;
            }
        }
        return true;
    }
    if ((*st).cpuFallback == NULL) {
        return false;
    }
    for (u32 y = 0u; y < (*st).height; y = y + 1u) {
        memcpy(outPixels.ptr + (((bytes) y) * rowStrideBytes),
               (*st).cpuFallback + (((bytes) y) * ((bytes) (*st).strideBytes)),
               rowBytes);
    }
    return true;
}

fn vulkan_backing_free(u64 backingHandle)
{
    if (backingHandle == 0u) {
        return;
    }
    VulkanShimBacking *st = (VulkanShimBacking*) (uintptr_t) backingHandle;
    if ((*st).vkBufHandle != 0u) {
        vulkan_buffer_free((*st).vkBufHandle);
        (*st).vkBufHandle = 0u;
    }
    if ((*st).cpuFallback != NULL) {
        free((*st).cpuFallback);
        (*st).cpuFallback = NULL;
    }
    free(st);
}

u32 vulkan_bindless_register_rgba(VexSlice_u8 pixels, u32 width, u32 height,
                                  bytes rowStrideBytes, u32 pixelFormat)
{
    if (pixels.ptr == NULL || width == 0u || height == 0u || rowStrideBytes == 0u) {
        return 0u;
    }
    if (pixels.len < rowStrideBytes * ((bytes) height)) {
        return 0u;
    }
    VulkanBindless_lock();
    VulkanBindless_ensureInit();
    u32 slot = VulkanBindless_allocSlot();
    if (slot == 0u) {
        VulkanBindless_unlock();
        return 0u;
    }
    VulkanBindlessEntry entry;
    if (!VulkanBindless_createRgbaEntry(pixels, width, height, rowStrideBytes, pixelFormat, &entry)) {
        g_vex_vk_bindless.occupied[slot] = false;
        g_vex_vk_bindless.activeCount = g_vex_vk_bindless.activeCount - 1u;
        g_vex_vk_bindless.freeStack[g_vex_vk_bindless.freeTop] = slot;
        g_vex_vk_bindless.freeTop = g_vex_vk_bindless.freeTop + 1u;
        VulkanBindless_unlock();
        return 0u;
    }
    g_vex_vk_bindless.genCounter = g_vex_vk_bindless.genCounter + 1u;
    u64 resId = 0x564B000000000000ULL | ((g_vex_vk_bindless.genCounter & 0xFFFFULL) << 32) | (u64) slot;
    g_vex_vk_bindless.entries[slot] = entry;
    VulkanBindless_writeSlotId(slot, resId);
    VulkanBindless_unlock();
    return slot;
}

u32 vulkan_bindless_register_backing(u64 backingHandle, u32 width, u32 height, u32 pixelFormat)
{
    if (backingHandle == 0u || width == 0u || height == 0u) {
        return 0u;
    }
    VulkanBindless_lock();
    VulkanBindless_ensureInit();
    u32 slot = VulkanBindless_allocSlot();
    if (slot == 0u) {
        VulkanBindless_unlock();
        return 0u;
    }
    VulkanBindlessEntry entry;
    (void) VulkanBindless_createBackingEntry(backingHandle, width, height, pixelFormat, &entry);
    g_vex_vk_bindless.genCounter = g_vex_vk_bindless.genCounter + 1u;
    u64 resId = 0x564B000000000000ULL | ((g_vex_vk_bindless.genCounter & 0xFFFFULL) << 32) | (u64) slot;
    g_vex_vk_bindless.entries[slot] = entry;
    VulkanBindless_writeSlotId(slot, resId);
    VulkanBindless_unlock();
    return slot;
}

bool vulkan_bindless_replace_rgba(u32 slot, VexSlice_u8 pixels, u32 width, u32 height,
                                  bytes rowStrideBytes, u32 pixelFormat)
{
    if (slot == 0u || slot >= VEX_VK_BINDLESS_MAX_SLOTS || pixels.ptr == NULL || width == 0u || height == 0u || rowStrideBytes == 0u) {
        return false;
    }
    if (pixels.len < rowStrideBytes * ((bytes) height)) {
        return false;
    }
    VulkanBindless_lock();
    VulkanBindless_ensureInit();
    if (!g_vex_vk_bindless.occupied[slot]) {
        VulkanBindless_unlock();
        return false;
    }
    VulkanBindlessEntry newEntry;
    if (!VulkanBindless_createRgbaEntry(pixels, width, height, rowStrideBytes, pixelFormat, &newEntry)) {
        VulkanBindless_unlock();
        return false;
    }
    VulkanBindlessEntry oldEntry = g_vex_vk_bindless.entries[slot];
    g_vex_vk_bindless.entries[slot] = newEntry;
    g_vex_vk_bindless.genCounter = g_vex_vk_bindless.genCounter + 1u;
    u64 resId = 0x564B000000000000ULL | ((g_vex_vk_bindless.genCounter & 0xFFFFULL) << 32) | (u64) slot;
    VulkanBindless_writeSlotId(slot, resId);
    VulkanBindless_retireEntry(oldEntry);
    VulkanBindless_unlock();
    return true;
}

bool vulkan_bindless_replace_backing(u32 slot, u64 backingHandle, u32 width, u32 height, u32 pixelFormat)
{
    if (slot == 0u || slot >= VEX_VK_BINDLESS_MAX_SLOTS || backingHandle == 0u || width == 0u || height == 0u) {
        return false;
    }
    VulkanBindless_lock();
    VulkanBindless_ensureInit();
    if (!g_vex_vk_bindless.occupied[slot]) {
        VulkanBindless_unlock();
        return false;
    }
    VulkanBindlessEntry newEntry;
    (void) VulkanBindless_createBackingEntry(backingHandle, width, height, pixelFormat, &newEntry);
    VulkanBindlessEntry oldEntry = g_vex_vk_bindless.entries[slot];
    g_vex_vk_bindless.entries[slot] = newEntry;
    g_vex_vk_bindless.genCounter = g_vex_vk_bindless.genCounter + 1u;
    u64 resId = 0x564B000000000000ULL | ((g_vex_vk_bindless.genCounter & 0xFFFFULL) << 32) | (u64) slot;
    VulkanBindless_writeSlotId(slot, resId);
    VulkanBindless_retireEntry(oldEntry);
    VulkanBindless_unlock();
    return true;
}

fn vulkan_bindless_unregister(u32 slot)
{
    if (slot == 0u || slot >= VEX_VK_BINDLESS_MAX_SLOTS) {
        return;
    }
    VulkanBindless_lock();
    VulkanBindless_ensureInit();
    if (!g_vex_vk_bindless.occupied[slot]) {
        VulkanBindless_unlock();
        return;
    }
    VulkanBindless_writeSlotId(slot, g_vex_vk_bindless.resourceIds[0]);
    VulkanBindlessEntry oldEntry = g_vex_vk_bindless.entries[slot];
    memset(&g_vex_vk_bindless.entries[slot], 0, sizeof(VulkanBindlessEntry));
    VulkanBindless_retireEntry(oldEntry);
    g_vex_vk_bindless.occupied[slot] = false;
    if (g_vex_vk_bindless.activeCount > 0u) {
        g_vex_vk_bindless.activeCount = g_vex_vk_bindless.activeCount - 1u;
    }
    g_vex_vk_bindless.freeStack[g_vex_vk_bindless.freeTop] = slot;
    g_vex_vk_bindless.freeTop = g_vex_vk_bindless.freeTop + 1u;
    VulkanBindless_unlock();
}

fn vulkan_bindless_advance_frame(void)
{
    VulkanBindless_lock();
    VulkanBindless_ensureInit();
    g_vex_vk_bindless.frameIndex = g_vex_vk_bindless.frameIndex + 1u;
    u32 bucket = (u32) (g_vex_vk_bindless.frameIndex % VEX_VK_BINDLESS_RETIRE_FRAMES);
    u32 cnt = g_vex_vk_bindless.retireCounts[bucket];
    for (u32 i = 0u; i < cnt; i = i + 1u) {
        VulkanBindless_freeEntry(&g_vex_vk_bindless.retireRing[bucket][i]);
    }
    g_vex_vk_bindless.retireCounts[bucket] = 0u;
    VulkanBindless_unlock();
}

u64 vulkan_bindless_slot_resource_id(u32 slot)
{
    VulkanBindless_lock();
    VulkanBindless_ensureInit();
    u64 id = (slot < VEX_VK_BINDLESS_MAX_SLOTS) ? g_vex_vk_bindless.resourceIds[slot] : g_vex_vk_bindless.resourceIds[0];
    VulkanBindless_unlock();
    return id;
}

u64 vulkan_bindless_table_buffer(void)
{
    VulkanBindless_lock();
    VulkanBindless_ensureInit();
    u64 buf = g_vex_vk_bindless.tableBufHandle;
    VulkanBindless_unlock();
    return buf;
}

u32 vulkan_bindless_slot_count(void)
{
    VulkanBindless_lock();
    VulkanBindless_ensureInit();
    u32 cnt = g_vex_vk_bindless.activeCount;
    VulkanBindless_unlock();
    return cnt;
}
