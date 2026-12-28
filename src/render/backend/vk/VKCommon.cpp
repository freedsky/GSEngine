// Vulkan 后端的上下文实现 + VMA 的唯一实现单元。
//
// VMA 是 header-only 库，必须恰好有一个 .cpp 在 include vk_mem_alloc.h 之前
// 定义 VMA_IMPLEMENTATION。放在这里是因为本文件本来就只属于 vk 后端内部，
// 不会把 VMA 的符号泄漏到别的后端；其它 vk/*.cpp 只拿到 VKCommon.h 里的声明。

#define VMA_IMPLEMENTATION
#include "render/backend/vk/VKCommon.h"

#include "core/Log.h"
#include "platform/Window.h"
#include "render/backend/vk/VKSwapchain.h"

#include <algorithm>
#include <string_view>
#include <utility>

namespace gs {
namespace vk {
namespace {

[[nodiscard]] bool HasInstanceLayer(const char* name) {
    u32 count = 0;
    if (vkEnumerateInstanceLayerProperties(&count, nullptr) != VK_SUCCESS || count == 0) {
        return false;
    }
    std::vector<VkLayerProperties> layers(count);
    if (vkEnumerateInstanceLayerProperties(&count, layers.data()) != VK_SUCCESS) {
        return false;
    }
    for (const VkLayerProperties& layer : layers) {
        if (std::string_view(layer.layerName) == name) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool HasInstanceExtension(const char* name) {
    u32 count = 0;
    if (vkEnumerateInstanceExtensionProperties(nullptr, &count, nullptr) != VK_SUCCESS ||
        count == 0) {
        return false;
    }
    std::vector<VkExtensionProperties> extensions(count);
    if (vkEnumerateInstanceExtensionProperties(nullptr, &count, extensions.data()) !=
        VK_SUCCESS) {
        return false;
    }
    for (const VkExtensionProperties& extension : extensions) {
        if (std::string_view(extension.extensionName) == name) {
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool HasDeviceExtension(VkPhysicalDevice device, const char* name) {
    u32 count = 0;
    if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, nullptr) != VK_SUCCESS ||
        count == 0) {
        return false;
    }
    std::vector<VkExtensionProperties> extensions(count);
    if (vkEnumerateDeviceExtensionProperties(device, nullptr, &count, extensions.data()) !=
        VK_SUCCESS) {
        return false;
    }
    for (const VkExtensionProperties& extension : extensions) {
        if (std::string_view(extension.extensionName) == name) {
            return true;
        }
    }
    return false;
}

// 找一个同时支持 graphics + present 的队列族（首选，单队列最简单）；
// 找不到时退回"图形族 + 呈现族分开"。
[[nodiscard]] bool FindQueueFamilies(VkPhysicalDevice device, VkSurfaceKHR surface,
                                     u32* graphicsOut, u32* presentOut) {
    u32 count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(device, &count, nullptr);
    if (count == 0) {
        return false;
    }
    std::vector<VkQueueFamilyProperties> families(count);
    vkGetPhysicalDeviceQueueFamilyProperties(device, &count, families.data());

    for (u32 i = 0; i < count; ++i) {
        if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) == 0) {
            continue;
        }
        VkBool32 supported = VK_FALSE;
        if (vkGetPhysicalDeviceSurfaceSupportKHR(device, i, surface, &supported) != VK_SUCCESS) {
            continue;
        }
        if (supported == VK_TRUE) {
            *graphicsOut = i;
            *presentOut = i;
            return true;
        }
    }

    u32 graphics = UINT32_MAX;
    u32 present = UINT32_MAX;
    for (u32 i = 0; i < count; ++i) {
        if ((families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) != 0 && graphics == UINT32_MAX) {
            graphics = i;
        }
        VkBool32 supported = VK_FALSE;
        if (vkGetPhysicalDeviceSurfaceSupportKHR(device, i, surface, &supported) == VK_SUCCESS &&
            supported == VK_TRUE && present == UINT32_MAX) {
            present = i;
        }
    }
    if (graphics == UINT32_MAX || present == UINT32_MAX) {
        return false;
    }
    *graphicsOut = graphics;
    *presentOut = present;
    return true;
}

} // namespace

// ---- 名字转换（只用于日志）----

const char* ResultName(VkResult result) noexcept {
    switch (result) {
        case VK_SUCCESS: return "VK_SUCCESS";
        case VK_NOT_READY: return "VK_NOT_READY";
        case VK_TIMEOUT: return "VK_TIMEOUT";
        case VK_EVENT_SET: return "VK_EVENT_SET";
        case VK_EVENT_RESET: return "VK_EVENT_RESET";
        case VK_INCOMPLETE: return "VK_INCOMPLETE";
        case VK_ERROR_OUT_OF_HOST_MEMORY: return "VK_ERROR_OUT_OF_HOST_MEMORY";
        case VK_ERROR_OUT_OF_DEVICE_MEMORY: return "VK_ERROR_OUT_OF_DEVICE_MEMORY";
        case VK_ERROR_INITIALIZATION_FAILED: return "VK_ERROR_INITIALIZATION_FAILED";
        case VK_ERROR_DEVICE_LOST: return "VK_ERROR_DEVICE_LOST";
        case VK_ERROR_MEMORY_MAP_FAILED: return "VK_ERROR_MEMORY_MAP_FAILED";
        case VK_ERROR_LAYER_NOT_PRESENT: return "VK_ERROR_LAYER_NOT_PRESENT";
        case VK_ERROR_EXTENSION_NOT_PRESENT: return "VK_ERROR_EXTENSION_NOT_PRESENT";
        case VK_ERROR_FEATURE_NOT_PRESENT: return "VK_ERROR_FEATURE_NOT_PRESENT";
        case VK_ERROR_INCOMPATIBLE_DRIVER: return "VK_ERROR_INCOMPATIBLE_DRIVER";
        case VK_ERROR_TOO_MANY_OBJECTS: return "VK_ERROR_TOO_MANY_OBJECTS";
        case VK_ERROR_FORMAT_NOT_SUPPORTED: return "VK_ERROR_FORMAT_NOT_SUPPORTED";
        case VK_ERROR_SURFACE_LOST_KHR: return "VK_ERROR_SURFACE_LOST_KHR";
        case VK_ERROR_NATIVE_WINDOW_IN_USE_KHR: return "VK_ERROR_NATIVE_WINDOW_IN_USE_KHR";
        case VK_SUBOPTIMAL_KHR: return "VK_SUBOPTIMAL_KHR";
        case VK_ERROR_OUT_OF_DATE_KHR: return "VK_ERROR_OUT_OF_DATE_KHR";
        case VK_ERROR_INCOMPATIBLE_DISPLAY_KHR: return "VK_ERROR_INCOMPATIBLE_DISPLAY_KHR";
        case VK_ERROR_VALIDATION_FAILED_EXT: return "VK_ERROR_VALIDATION_FAILED_EXT";
        default: return "VK_RESULT_UNKNOWN";
    }
}

const char* PresentModeName(VkPresentModeKHR mode) noexcept {
    switch (mode) {
        case VK_PRESENT_MODE_IMMEDIATE_KHR: return "IMMEDIATE";
        case VK_PRESENT_MODE_MAILBOX_KHR: return "MAILBOX";
        case VK_PRESENT_MODE_FIFO_KHR: return "FIFO";
        case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "FIFO_RELAXED";
        case VK_PRESENT_MODE_SHARED_DEMAND_REFRESH_KHR: return "SHARED_DEMAND_REFRESH";
        case VK_PRESENT_MODE_SHARED_CONTINUOUS_REFRESH_KHR: return "SHARED_CONTINUOUS_REFRESH";
        default: return "UNKNOWN";
    }
}

const char* FormatName(VkFormat format) noexcept {
    switch (format) {
        case VK_FORMAT_B8G8R8A8_UNORM: return "B8G8R8A8_UNORM";
        case VK_FORMAT_B8G8R8A8_SRGB: return "B8G8R8A8_SRGB";
        case VK_FORMAT_R8G8B8A8_UNORM: return "R8G8B8A8_UNORM";
        case VK_FORMAT_R8G8B8A8_SRGB: return "R8G8B8A8_SRGB";
        case VK_FORMAT_R16G16B16A16_SFLOAT: return "R16G16B16A16_SFLOAT";
        default: return "OTHER";
    }
}

const char* DeviceTypeName(VkPhysicalDeviceType type) noexcept {
    switch (type) {
        case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: return "集成显卡";
        case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: return "独立显卡";
        case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: return "虚拟显卡";
        case VK_PHYSICAL_DEVICE_TYPE_CPU: return "CPU 软件实现";
        default: return "其他设备";
    }
}

bool Check(VkResult result, const char* what) noexcept {
    if (result == VK_SUCCESS) {
        return true;
    }
    GS_LOG_ERROR("Vulkan: {} 失败: {} ({})", what != nullptr ? what : "?",
                 ResultName(result), static_cast<int>(result));
    return false;
}

// ---- VKContext ----

VKContext::VKContext() = default;

VKContext::~VKContext() {
    Shutdown();
}

bool VKContext::Init(IWindow& window) {
    if (m_Device != VK_NULL_HANDLE) {
        Shutdown();   // 重复 Init：按旧状态收尾再重建，保证行为确定。
    }
    m_Window = &window;

    const VkResult volkResult = volkInitialize();
    if (volkResult != VK_SUCCESS) {
        GS_LOG_ERROR(
            "Vulkan: volkInitialize 失败（{}）—— 系统缺少 vulkan-1.dll 或加载器版本过低，"
            "请安装显卡驱动 / Vulkan Runtime",
            ResultName(volkResult));
        m_Window = nullptr;
        return false;
    }

    if (!CreateInstance()) {
        Shutdown();
        return false;
    }

    // surface 先建出来（选物理设备要查询它支持哪些队列族/格式），随后交给交换链持有并负责销毁。
    const VkSurfaceKHR surface = CreateSurface();
    if (surface == VK_NULL_HANDLE) {
        Shutdown();
        return false;
    }

    if (!PickPhysicalDevice(surface) || !CreateDevice() || !CreateAllocator() ||
        !CreateDescriptors() || !CreateImmediate()) {
        // 还没交给交换链持有：手动销毁 surface（必须先于 VkInstance 销毁）。
        if (m_Window != nullptr && m_Instance != VK_NULL_HANDLE) {
            m_Window->DestroyVulkanSurface(m_Instance, reinterpret_cast<void*>(surface));
        }
        Shutdown();
        return false;
    }

    m_Swapchain = std::make_unique<VKSwapchain>();
    if (!m_Swapchain->Create(*this, window, surface, window.VsyncEnabled())) {
        Shutdown();
        return false;
    }
    m_SwapchainGeneration = 1;
    m_SwapchainOutOfDate = false;

    if (!CreateFrameSlots()) {
        Shutdown();
        return false;
    }

    const VkPhysicalDeviceProperties& props = m_DeviceProperties;
    GS_LOG_INFO("Vulkan {}.{}.{} | {} | {} | 驱动 0x{:X} | 呈现模式 {} | 交换链 {} 张 {} {}x{}",
                VK_API_VERSION_MAJOR(props.apiVersion), VK_API_VERSION_MINOR(props.apiVersion),
                VK_API_VERSION_PATCH(props.apiVersion), props.deviceName,
                DeviceTypeName(props.deviceType), props.driverVersion,
                PresentModeName(m_Swapchain->PresentMode()), m_Swapchain->ImageCount(),
                FormatName(m_Swapchain->Format()), m_Swapchain->Extent().width,
                m_Swapchain->Extent().height);
    return true;
}

void VKContext::Shutdown() {
    if (m_Device != VK_NULL_HANDLE) {
        // 设备空闲后，延迟队列里的全部资源才能安全销毁（它们可能正被最后一帧引用）。
        if (vkDeviceWaitIdle(m_Device) != VK_SUCCESS) {
            GS_LOG_WARN("Vulkan: Shutdown 时 vkDeviceWaitIdle 未返回成功");
        }
        FlushAllDeferred();
        // 延迟销毁队列是多轮排空的（回调里还可能再 DeferDestroy）。清空后仍有残留说明
        // 析构链出现自引用或泄漏：在销毁设备前明确告警，而不是让校验层在退出时才发现。
        for (const FrameSlot& slot : m_Slots) {
            if (!slot.deferred.empty()) {
                GS_LOG_WARN("Vulkan: 退出时仍有 {} 个延迟销毁任务未能执行（随设备销毁回收）",
                            slot.deferred.size());
            }
        }
    }

    // 顺序即依赖：交换链（含 surface，必须先于窗口与实例销毁）→ 帧槽 → VMA → 设备
    // → 调试信使 → 实例。
    if (m_Swapchain != nullptr) {
        m_Swapchain->Destroy();
        m_Swapchain.reset();
    }
    DestroyFrameSlots();
    DestroyImmediate();
    DestroyDescriptors();
    m_FrameSlot = 0;
    m_FrameSerial = 0;
    m_LastSubmittedSlot = 0;
    m_HasSubmitted = false;
    m_Recording = false;
    m_SwapchainGeneration = 0;
    m_SwapchainOutOfDate = false;

    if (m_Allocator != VK_NULL_HANDLE) {
        vmaDestroyAllocator(m_Allocator);
        m_Allocator = VK_NULL_HANDLE;
    }
    if (m_Device != VK_NULL_HANDLE) {
        vkDestroyDevice(m_Device, nullptr);
        m_Device = VK_NULL_HANDLE;
    }
    m_GraphicsQueue = VK_NULL_HANDLE;
    m_PresentQueue = VK_NULL_HANDLE;
    m_PhysicalDevice = VK_NULL_HANDLE;
    if (m_DebugMessenger != VK_NULL_HANDLE && m_Instance != VK_NULL_HANDLE) {
        vkDestroyDebugUtilsMessengerEXT(m_Instance, m_DebugMessenger, nullptr);
    }
    m_DebugMessenger = VK_NULL_HANDLE;
    if (m_Instance != VK_NULL_HANDLE) {
        vkDestroyInstance(m_Instance, nullptr);
        m_Instance = VK_NULL_HANDLE;
    }
    m_ValidationEnabled = false;
    m_Window = nullptr;
}

bool VKContext::CreateInstance() {
#ifndef NDEBUG
    // 校验层只在 Debug 下尝试启用：没有也能跑，只是没有校验提示。
    if (HasInstanceLayer("VK_LAYER_KHRONOS_validation")) {
        m_ValidationEnabled = true;
    } else {
        GS_LOG_INFO(
            "Vulkan: 未找到 VK_LAYER_KHRONOS_validation（校验层未启用；"
            "着色器/API 错误不会有校验提示）");
    }
#endif

    // surface 扩展：SDL 在 Windows 上要求的实例扩展（与 SDL_Vulkan_GetInstanceExtensions 一致）。
    // render 层不 include SDL，所以这里直接写名字；Windows 桌面是引擎唯一目标平台。
    std::vector<const char*> extensions;
    extensions.push_back("VK_KHR_surface");
    extensions.push_back("VK_KHR_win32_surface");

    const bool debugUtils =
        m_ValidationEnabled && HasInstanceExtension("VK_EXT_debug_utils");
    if (debugUtils) {
        extensions.push_back("VK_EXT_debug_utils");
    }

    VkApplicationInfo appInfo{};
    appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    appInfo.pApplicationName = "GSEngine";
    appInfo.applicationVersion = VK_MAKE_API_VERSION(0, 1, 0, 0);
    appInfo.pEngineName = "GSEngine";
    appInfo.engineVersion = VK_MAKE_API_VERSION(0, 1, 0, 0);
    appInfo.apiVersion = VK_API_VERSION_1_1;   // 目标 API 1.1+（Windows 10/11 驱动普遍满足）

    VkInstanceCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    createInfo.pApplicationInfo = &appInfo;
    createInfo.enabledExtensionCount = static_cast<u32>(extensions.size());
    createInfo.ppEnabledExtensionNames = extensions.data();

    const char* validationLayer = "VK_LAYER_KHRONOS_validation";
    if (m_ValidationEnabled) {
        createInfo.enabledLayerCount = 1;
        createInfo.ppEnabledLayerNames = &validationLayer;
    }

    const VkResult result = vkCreateInstance(&createInfo, nullptr, &m_Instance);
    if (result != VK_SUCCESS) {
        GS_LOG_ERROR("Vulkan: vkCreateInstance 失败: {} ({})", ResultName(result),
                     static_cast<int>(result));
        m_Instance = VK_NULL_HANDLE;
        return false;
    }

    // 加载实例级函数指针（物理设备枚举、surface、调试信使……）。
    volkLoadInstance(m_Instance);

    if (m_ValidationEnabled) {
        if (debugUtils) {
            VkDebugUtilsMessengerCreateInfoEXT messenger{};
            messenger.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
            messenger.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                                        VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                                    VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                                    VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
            messenger.pfnUserCallback = &VKContext::DebugCallback;
            const VkResult messengerResult = vkCreateDebugUtilsMessengerEXT(
                m_Instance, &messenger, nullptr, &m_DebugMessenger);
            if (messengerResult != VK_SUCCESS) {
                m_DebugMessenger = VK_NULL_HANDLE;
                GS_LOG_WARN("Vulkan: 调试信使创建失败（{}），校验层消息不会输出",
                            ResultName(messengerResult));
            }
        }
        GS_LOG_INFO("Vulkan: 校验层已启用（VK_LAYER_KHRONOS_validation）");
    }
    return true;
}

VkSurfaceKHR VKContext::CreateSurface() {
    if (m_Window == nullptr) {
        GS_LOG_ERROR("Vulkan: 创建 surface 时窗口为空");
        return VK_NULL_HANDLE;
    }
    void* surface = nullptr;
    if (!m_Window->CreateVulkanSurface(m_Instance, &surface) || surface == nullptr) {
        GS_LOG_ERROR("Vulkan: 创建窗口 surface 失败（SDL_Vulkan_CreateSurface）");
        return VK_NULL_HANDLE;
    }
    return reinterpret_cast<VkSurfaceKHR>(surface);
}

bool VKContext::PickPhysicalDevice(VkSurfaceKHR surface) {
    u32 deviceCount = 0;
    if (!GS_VK_CHECK(vkEnumeratePhysicalDevices(m_Instance, &deviceCount, nullptr),
                     "vkEnumeratePhysicalDevices")) {
        return false;
    }
    if (deviceCount == 0) {
        GS_LOG_ERROR("Vulkan: 没有找到支持 Vulkan 的物理设备（显卡驱动未安装或硬件不支持）");
        return false;
    }
    std::vector<VkPhysicalDevice> devices(deviceCount);
    if (!GS_VK_CHECK(vkEnumeratePhysicalDevices(m_Instance, &deviceCount, devices.data()),
                     "vkEnumeratePhysicalDevices")) {
        return false;
    }

    int bestScore = -1;
    VkPhysicalDevice bestDevice = VK_NULL_HANDLE;
    u32 bestGraphics = 0;
    u32 bestPresent = 0;
    VkPhysicalDeviceProperties bestProps{};

    for (VkPhysicalDevice device : devices) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(device, &props);

        if (props.apiVersion < VK_API_VERSION_1_1) {
            GS_LOG_INFO("Vulkan: 跳过 {}（API 版本 {}.{} 低于 1.1）", props.deviceName,
                        VK_API_VERSION_MAJOR(props.apiVersion),
                        VK_API_VERSION_MINOR(props.apiVersion));
            continue;
        }
        if (!HasDeviceExtension(device, VK_KHR_SWAPCHAIN_EXTENSION_NAME)) {
            GS_LOG_INFO("Vulkan: 跳过 {}（不支持 VK_KHR_swapchain）", props.deviceName);
            continue;
        }
        u32 graphics = 0;
        u32 present = 0;
        if (!FindQueueFamilies(device, surface, &graphics, &present)) {
            GS_LOG_INFO("Vulkan: 跳过 {}（没有可用于图形 + 呈现的队列族）", props.deviceName);
            continue;
        }

        // 评分：独显 > 集显 > 虚拟 > 其他；同类型优先 API 版本更新的（例如支持 1.3 的优先）。
        int score = 50;
        switch (props.deviceType) {
            case VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU: score = 300; break;
            case VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU: score = 200; break;
            case VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU: score = 100; break;
            default: break;
        }
        score += static_cast<int>(VK_API_VERSION_MINOR(props.apiVersion));

        if (score > bestScore) {
            bestScore = score;
            bestDevice = device;
            bestGraphics = graphics;
            bestPresent = present;
            bestProps = props;
        }
    }

    if (bestDevice == VK_NULL_HANDLE) {
        GS_LOG_ERROR("Vulkan: 没有满足要求的物理设备（需要 API 1.1+、VK_KHR_swapchain 与图形+呈现队列）");
        return false;
    }

    m_PhysicalDevice = bestDevice;
    m_GraphicsFamily = bestGraphics;
    m_PresentFamily = bestPresent;
    m_DeviceProperties = bestProps;
    GS_LOG_INFO("Vulkan: 已选择物理设备 {}（graphics 队列族 {}，present 队列族{}）",
                bestProps.deviceName, bestGraphics,
                bestGraphics == bestPresent ? " 同族" : " 独立");
    return true;
}

bool VKContext::CreateDevice() {
    const float priority = 1.0f;

    std::vector<VkDeviceQueueCreateInfo> queueInfos;
    VkDeviceQueueCreateInfo graphicsInfo{};
    graphicsInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    graphicsInfo.queueFamilyIndex = m_GraphicsFamily;
    graphicsInfo.queueCount = 1;
    graphicsInfo.pQueuePriorities = &priority;
    queueInfos.push_back(graphicsInfo);

    if (m_PresentFamily != m_GraphicsFamily) {
        VkDeviceQueueCreateInfo presentInfo{};
        presentInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        presentInfo.queueFamilyIndex = m_PresentFamily;
        presentInfo.queueCount = 1;
        presentInfo.pQueuePriorities = &priority;
        queueInfos.push_back(presentInfo);
    }

    // 全关：2D 管线不需要任何可选特性（无深度、无几何着色器、无各向异性）。
    VkPhysicalDeviceFeatures enabledFeatures{};
    const char* deviceExtensions[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};

    VkDeviceCreateInfo createInfo{};
    createInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    createInfo.queueCreateInfoCount = static_cast<u32>(queueInfos.size());
    createInfo.pQueueCreateInfos = queueInfos.data();
    createInfo.enabledExtensionCount = 1;
    createInfo.ppEnabledExtensionNames = deviceExtensions;
    createInfo.pEnabledFeatures = &enabledFeatures;

    if (!GS_VK_CHECK(vkCreateDevice(m_PhysicalDevice, &createInfo, nullptr, &m_Device),
                     "vkCreateDevice")) {
        m_Device = VK_NULL_HANDLE;
        return false;
    }

    // 加载设备级函数指针（vkCmd* / vkQueueSubmit / vkAcquireNextImageKHR ……）。
    volkLoadDevice(m_Device);

    vkGetDeviceQueue(m_Device, m_GraphicsFamily, 0, &m_GraphicsQueue);
    if (m_PresentFamily == m_GraphicsFamily) {
        m_PresentQueue = m_GraphicsQueue;
    } else {
        vkGetDeviceQueue(m_Device, m_PresentFamily, 0, &m_PresentQueue);
    }
    if (m_GraphicsQueue == VK_NULL_HANDLE || m_PresentQueue == VK_NULL_HANDLE) {
        GS_LOG_ERROR("Vulkan: vkGetDeviceQueue 返回空队列");
        return false;
    }
    return true;
}

bool VKContext::CreateAllocator() {
    VmaAllocatorCreateInfo info{};
    info.instance = m_Instance;
    info.physicalDevice = m_PhysicalDevice;
    info.device = m_Device;
    // 与实例请求的 API 版本保持一致：VMA 据此决定是否走 1.1 的 vkGetPhysicalDeviceMemoryProperties2 等路径。
    info.vulkanApiVersion = VK_API_VERSION_1_1;

    // VK_NO_PROTOTYPES（volk）下 VMA 走动态函数：从 volk 的表里导入它需要的函数指针。
    // 注意必须在 volkLoadDevice 之后、instance/device 都有效时调用。
    VmaVulkanFunctions functions{};
    const VkResult importResult = vmaImportVulkanFunctionsFromVolk(&info, &functions);
    if (!GS_VK_CHECK(importResult, "vmaImportVulkanFunctionsFromVolk")) {
        return false;
    }
    info.pVulkanFunctions = &functions;

    if (!GS_VK_CHECK(vmaCreateAllocator(&info, &m_Allocator), "vmaCreateAllocator")) {
        m_Allocator = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

bool VKContext::CreateDescriptors() {
    // M17.4：set 0 扩为 4 个 combined image sampler（binding 0 = 基础贴图，1..3 = 权重层贴图）。
    VkDescriptorSetLayoutBinding bindings[4]{};
    for (u32 i = 0; i < 4; ++i) {
        bindings[i].binding = i;
        bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[i].descriptorCount = 1;
        bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }

    VkDescriptorSetLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    layoutInfo.bindingCount = 4;
    layoutInfo.pBindings = bindings;
    if (!GS_VK_CHECK(vkCreateDescriptorSetLayout(m_Device, &layoutInfo, nullptr,
                                                 &m_TextureSetLayout),
                     "vkCreateDescriptorSetLayout(纹理)")) {
        m_TextureSetLayout = VK_NULL_HANDLE;
        return false;
    }

    // 2048 个纹理描述符集：2D 引擎的资源数量远小于此；单独释放不做（随池销毁），
    // 热重载走原地 vkUpdateDescriptorSets，不消耗新集合。
    constexpr u32 kMaxTextureSets = 2048;
    VkDescriptorPoolSize poolSize{};
    poolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    poolSize.descriptorCount = kMaxTextureSets * 4;

    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.maxSets = kMaxTextureSets;
    poolInfo.poolSizeCount = 1;
    poolInfo.pPoolSizes = &poolSize;
    if (!GS_VK_CHECK(vkCreateDescriptorPool(m_Device, &poolInfo, nullptr, &m_DescriptorPool),
                     "vkCreateDescriptorPool(纹理)")) {
        m_DescriptorPool = VK_NULL_HANDLE;
        return false;
    }

    // ---- set 1：光照/材质 UBO 布局（binding 0 = UNIFORM_BUFFER）----
    VkDescriptorSetLayoutBinding uboBinding{};
    uboBinding.binding = 0;
    uboBinding.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    uboBinding.descriptorCount = 1;
    uboBinding.stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo uboLayoutInfo{};
    uboLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    uboLayoutInfo.bindingCount = 1;
    uboLayoutInfo.pBindings = &uboBinding;
    if (!GS_VK_CHECK(vkCreateDescriptorSetLayout(m_Device, &uboLayoutInfo, nullptr,
                                                 &m_UniformSetLayout),
                     "vkCreateDescriptorSetLayout(UBO)")) {
        m_UniformSetLayout = VK_NULL_HANDLE;
        return false;
    }

    constexpr u32 kMaxUniformSets = 64;
    VkDescriptorPoolSize uboPoolSize{};
    uboPoolSize.type = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    uboPoolSize.descriptorCount = kMaxUniformSets;
    VkDescriptorPoolCreateInfo uboPoolInfo{};
    uboPoolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    uboPoolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    uboPoolInfo.maxSets = kMaxUniformSets;
    uboPoolInfo.poolSizeCount = 1;
    uboPoolInfo.pPoolSizes = &uboPoolSize;
    if (!GS_VK_CHECK(vkCreateDescriptorPool(m_Device, &uboPoolInfo, nullptr,
                                            &m_UniformDescriptorPool),
                     "vkCreateDescriptorPool(UBO)")) {
        m_UniformDescriptorPool = VK_NULL_HANDLE;
        return false;
    }

    // ---- set 2：阴影采样器布局（binding 0 级联 / binding 1 聚光，片段阶段）----
    VkDescriptorSetLayoutBinding shadowBindings[2]{};
    shadowBindings[0].binding = 0;
    shadowBindings[0].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    shadowBindings[0].descriptorCount = 1;
    shadowBindings[0].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    shadowBindings[1].binding = 1;
    shadowBindings[1].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    shadowBindings[1].descriptorCount = 1;
    shadowBindings[1].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo shadowLayoutInfo{};
    shadowLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    shadowLayoutInfo.bindingCount = 2;
    shadowLayoutInfo.pBindings = shadowBindings;
    if (!GS_VK_CHECK(vkCreateDescriptorSetLayout(m_Device, &shadowLayoutInfo, nullptr,
                                                 &m_ShadowSetLayout),
                     "vkCreateDescriptorSetLayout(阴影)")) {
        m_ShadowSetLayout = VK_NULL_HANDLE;
        return false;
    }

    constexpr u32 kMaxShadowSets = 16;
    VkDescriptorPoolSize shadowPoolSize{};
    shadowPoolSize.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    shadowPoolSize.descriptorCount = kMaxShadowSets * 2;
    VkDescriptorPoolCreateInfo shadowPoolInfo{};
    shadowPoolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    shadowPoolInfo.maxSets = kMaxShadowSets;
    shadowPoolInfo.poolSizeCount = 1;
    shadowPoolInfo.pPoolSizes = &shadowPoolSize;
    if (!GS_VK_CHECK(vkCreateDescriptorPool(m_Device, &shadowPoolInfo, nullptr,
                                            &m_ShadowDescriptorPool),
                     "vkCreateDescriptorPool(阴影)")) {
        m_ShadowDescriptorPool = VK_NULL_HANDLE;
        return false;
    }

    // ---- 后处理链 set 0：binding 0/1 两个采样器（M15.5）----
    VkDescriptorSetLayoutBinding postBindings[2]{};
    for (int i = 0; i < 2; ++i) {
        postBindings[i].binding = static_cast<u32>(i);
        postBindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        postBindings[i].descriptorCount = 1;
        postBindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
    }
    VkDescriptorSetLayoutCreateInfo postLayoutInfo{};
    postLayoutInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    postLayoutInfo.bindingCount = 2;
    postLayoutInfo.pBindings = postBindings;
    if (!GS_VK_CHECK(vkCreateDescriptorSetLayout(m_Device, &postLayoutInfo, nullptr,
                                                 &m_PostSetLayout),
                     "vkCreateDescriptorSetLayout(后处理)")) {
        m_PostSetLayout = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

void VKContext::DestroyDescriptors() {
    if (m_Device != VK_NULL_HANDLE) {
        if (m_DescriptorPool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(m_Device, m_DescriptorPool, nullptr);
        }
        if (m_TextureSetLayout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(m_Device, m_TextureSetLayout, nullptr);
        }
        if (m_UniformDescriptorPool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(m_Device, m_UniformDescriptorPool, nullptr);
        }
        if (m_UniformSetLayout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(m_Device, m_UniformSetLayout, nullptr);
        }
        if (m_ShadowDescriptorPool != VK_NULL_HANDLE) {
            vkDestroyDescriptorPool(m_Device, m_ShadowDescriptorPool, nullptr);
        }
        if (m_ShadowSetLayout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(m_Device, m_ShadowSetLayout, nullptr);
        }
        if (m_PostSetLayout != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(m_Device, m_PostSetLayout, nullptr);
        }
    }
    m_DescriptorPool = VK_NULL_HANDLE;
    m_TextureSetLayout = VK_NULL_HANDLE;
    m_UniformDescriptorPool = VK_NULL_HANDLE;
    m_UniformSetLayout = VK_NULL_HANDLE;
    m_ShadowDescriptorPool = VK_NULL_HANDLE;
    m_ShadowSetLayout = VK_NULL_HANDLE;
    m_PostSetLayout = VK_NULL_HANDLE;
}

VkDescriptorSet VKContext::AllocateShadowDescriptorSet() {
    if (m_Device == VK_NULL_HANDLE || m_ShadowDescriptorPool == VK_NULL_HANDLE ||
        m_ShadowSetLayout == VK_NULL_HANDLE) {
        GS_LOG_ERROR("Vulkan: 阴影描述符集布局/池尚未创建，无法分配描述符集");
        return VK_NULL_HANDLE;
    }
    VkDescriptorSetAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocInfo.descriptorPool = m_ShadowDescriptorPool;
    allocInfo.descriptorSetCount = 1;
    allocInfo.pSetLayouts = &m_ShadowSetLayout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!GS_VK_CHECK(vkAllocateDescriptorSets(m_Device, &allocInfo, &set),
                     "vkAllocateDescriptorSets(阴影)")) {
        return VK_NULL_HANDLE;
    }
    return set;
}

VkDescriptorSet VKContext::AllocateUniformDescriptorSet() {
    if (m_Device == VK_NULL_HANDLE || m_UniformDescriptorPool == VK_NULL_HANDLE ||
        m_UniformSetLayout == VK_NULL_HANDLE) {
        GS_LOG_ERROR("Vulkan: UBO 描述符集布局/池尚未创建，无法分配描述符集");
        return VK_NULL_HANDLE;
    }
    VkDescriptorSetAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocInfo.descriptorPool = m_UniformDescriptorPool;
    allocInfo.descriptorSetCount = 1;
    allocInfo.pSetLayouts = &m_UniformSetLayout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!GS_VK_CHECK(vkAllocateDescriptorSets(m_Device, &allocInfo, &set),
                     "vkAllocateDescriptorSets(UBO)")) {
        return VK_NULL_HANDLE;
    }
    return set;
}

void VKContext::FreeUniformDescriptorSet(VkDescriptorSet set) {
    if (m_Device == VK_NULL_HANDLE || m_UniformDescriptorPool == VK_NULL_HANDLE ||
        set == VK_NULL_HANDLE) {
        return;
    }
    vkFreeDescriptorSets(m_Device, m_UniformDescriptorPool, 1, &set);
}

VkDescriptorSet VKContext::AllocateTextureDescriptorSet() {
    if (m_Device == VK_NULL_HANDLE || m_DescriptorPool == VK_NULL_HANDLE ||
        m_TextureSetLayout == VK_NULL_HANDLE) {
        GS_LOG_ERROR("Vulkan: 纹理描述符集布局/池尚未创建，无法分配描述符集");
        return VK_NULL_HANDLE;
    }
    VkDescriptorSetAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocInfo.descriptorPool = m_DescriptorPool;
    allocInfo.descriptorSetCount = 1;
    allocInfo.pSetLayouts = &m_TextureSetLayout;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!GS_VK_CHECK(vkAllocateDescriptorSets(m_Device, &allocInfo, &set),
                     "vkAllocateDescriptorSets(纹理)")) {
        return VK_NULL_HANDLE;
    }
    return set;
}

bool VKContext::CreateImmediate() {
    VkCommandPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    poolInfo.queueFamilyIndex = m_GraphicsFamily;
    if (!GS_VK_CHECK(vkCreateCommandPool(m_Device, &poolInfo, nullptr, &m_ImmediatePool),
                     "vkCreateCommandPool(immediate)")) {
        m_ImmediatePool = VK_NULL_HANDLE;
        return false;
    }

    VkCommandBufferAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocInfo.commandPool = m_ImmediatePool;
    allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocInfo.commandBufferCount = 1;
    if (!GS_VK_CHECK(vkAllocateCommandBuffers(m_Device, &allocInfo, &m_ImmediateBuffer),
                     "vkAllocateCommandBuffers(immediate)")) {
        m_ImmediateBuffer = VK_NULL_HANDLE;
        return false;
    }

    VkFenceCreateInfo fenceInfo{};
    fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    if (!GS_VK_CHECK(vkCreateFence(m_Device, &fenceInfo, nullptr, &m_ImmediateFence),
                     "vkCreateFence(immediate)")) {
        m_ImmediateFence = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

void VKContext::DestroyImmediate() {
    if (m_Device != VK_NULL_HANDLE) {
        if (m_ImmediateFence != VK_NULL_HANDLE) {
            vkDestroyFence(m_Device, m_ImmediateFence, nullptr);
        }
        if (m_ImmediatePool != VK_NULL_HANDLE) {
            // 命令缓冲随命令池释放。
            vkDestroyCommandPool(m_Device, m_ImmediatePool, nullptr);
        }
    }
    m_ImmediateFence = VK_NULL_HANDLE;
    m_ImmediateBuffer = VK_NULL_HANDLE;
    m_ImmediatePool = VK_NULL_HANDLE;
}

bool VKContext::ImmediateSubmit(const std::function<bool(VkCommandBuffer)>& record) {
    if (m_Device == VK_NULL_HANDLE || m_ImmediatePool == VK_NULL_HANDLE ||
        m_ImmediateBuffer == VK_NULL_HANDLE || m_ImmediateFence == VK_NULL_HANDLE || !record) {
        return false;
    }
    if (!GS_VK_CHECK(vkResetCommandPool(m_Device, m_ImmediatePool, 0),
                     "vkResetCommandPool(immediate)")) {
        return false;
    }
    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (!GS_VK_CHECK(vkBeginCommandBuffer(m_ImmediateBuffer, &beginInfo),
                     "vkBeginCommandBuffer(immediate)")) {
        return false;
    }
    if (!record(m_ImmediateBuffer)) {
        // 录制回调失败：不提交，只结束命令缓冲让下次可以重置（返回值忽略）。
        (void)vkEndCommandBuffer(m_ImmediateBuffer);
        return false;
    }
    if (!GS_VK_CHECK(vkEndCommandBuffer(m_ImmediateBuffer), "vkEndCommandBuffer(immediate)")) {
        return false;
    }
    if (!GS_VK_CHECK(vkResetFences(m_Device, 1, &m_ImmediateFence),
                     "vkResetFences(immediate)")) {
        return false;
    }
    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &m_ImmediateBuffer;
    if (!GS_VK_CHECK(vkQueueSubmit(m_GraphicsQueue, 1, &submitInfo, m_ImmediateFence),
                     "vkQueueSubmit(immediate)")) {
        return false;
    }
    if (!GS_VK_CHECK(vkWaitForFences(m_Device, 1, &m_ImmediateFence, VK_TRUE, UINT64_MAX),
                     "vkWaitForFences(immediate)")) {
        return false;
    }
    return true;
}

bool VKContext::WaitIdle() {
    if (m_Device == VK_NULL_HANDLE) {
        return false;
    }
    return GS_VK_CHECK(vkDeviceWaitIdle(m_Device), "vkDeviceWaitIdle");
}

bool VKContext::CreateFrameSlots() {
    for (u32 i = 0; i < kFramesInFlight; ++i) {
        FrameSlot& slot = m_Slots[i];

        VkCommandPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        poolInfo.queueFamilyIndex = m_GraphicsFamily;
        if (!GS_VK_CHECK(vkCreateCommandPool(m_Device, &poolInfo, nullptr, &slot.commandPool),
                         "vkCreateCommandPool")) {
            return false;
        }

        VkCommandBufferAllocateInfo allocInfo{};
        allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        allocInfo.commandPool = slot.commandPool;
        allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        allocInfo.commandBufferCount = 1;
        if (!GS_VK_CHECK(vkAllocateCommandBuffers(m_Device, &allocInfo, &slot.commandBuffer),
                         "vkAllocateCommandBuffers")) {
            return false;
        }

        // fence 初始 signaled：第一次 WaitFrameSlot 不会阻塞。
        VkFenceCreateInfo fenceInfo{};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (!GS_VK_CHECK(vkCreateFence(m_Device, &fenceInfo, nullptr, &slot.inFlightFence),
                         "vkCreateFence")) {
            return false;
        }

        VkSemaphoreCreateInfo semaphoreInfo{};
        semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
        if (!GS_VK_CHECK(vkCreateSemaphore(m_Device, &semaphoreInfo, nullptr, &slot.imageAvailable),
                         "vkCreateSemaphore")) {
            return false;
        }
    }
    m_FrameSlot = 0;
    m_FrameSerial = 0;
    m_LastSubmittedSlot = 0;
    m_HasSubmitted = false;
    m_Recording = false;
    return true;
}

void VKContext::DestroyFrameSlots() {
    if (m_Device == VK_NULL_HANDLE) {
        for (FrameSlot& slot : m_Slots) {
            slot = FrameSlot{};
        }
        return;
    }
    for (FrameSlot& slot : m_Slots) {
        if (slot.imageAvailable != VK_NULL_HANDLE) {
            vkDestroySemaphore(m_Device, slot.imageAvailable, nullptr);
        }
        if (slot.inFlightFence != VK_NULL_HANDLE) {
            vkDestroyFence(m_Device, slot.inFlightFence, nullptr);
        }
        if (slot.commandPool != VK_NULL_HANDLE) {
            // 命令缓冲随命令池一起释放，不需要单独 vkFreeCommandBuffers。
            vkDestroyCommandPool(m_Device, slot.commandPool, nullptr);
        }
        slot = FrameSlot{};
    }
}

void VKContext::FlushAllDeferred() {
    // 延迟删除里可能再 DeferDestroy（例如释放一个持有子资源的包装对象），所以多跑几轮直到清空。
    // 正常情况下 2 轮内必然结束；上限只是防将来写出自引用的析构。
    for (int pass = 0; pass < 4; ++pass) {
        bool any = false;
        for (FrameSlot& slot : m_Slots) {
            if (slot.deferred.empty()) {
                continue;
            }
            any = true;
            std::vector<std::function<void()>> pending = std::move(slot.deferred);
            slot.deferred.clear();
            for (auto& destroy : pending) {
                if (destroy) {
                    destroy();
                }
            }
        }
        if (!any) {
            break;
        }
    }
}

bool VKContext::WaitFrameSlot() {
    if (m_Device == VK_NULL_HANDLE) {
        return false;
    }
    FrameSlot& slot = m_Slots[m_FrameSlot];
    if (!GS_VK_CHECK(vkWaitForFences(m_Device, 1, &slot.inFlightFence, VK_TRUE, UINT64_MAX),
                     "vkWaitForFences")) {
        return false;
    }
    // 该槽上一轮提交已经完成：执行绑在它上面的延迟删除。先整体搬走，避免析构里再 DeferDestroy
    // 往同一个 vector push 时让迭代器失效。
    if (!slot.deferred.empty()) {
        std::vector<std::function<void()>> pending = std::move(slot.deferred);
        slot.deferred.clear();
        for (auto& destroy : pending) {
            if (destroy) {
                destroy();
            }
        }
    }
    return true;
}

bool VKContext::BeginRecording() {
    FrameSlot& slot = m_Slots[m_FrameSlot];
    if (!GS_VK_CHECK(vkResetCommandPool(m_Device, slot.commandPool, 0), "vkResetCommandPool")) {
        return false;
    }
    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (!GS_VK_CHECK(vkBeginCommandBuffer(slot.commandBuffer, &beginInfo),
                     "vkBeginCommandBuffer")) {
        return false;
    }
    m_Recording = true;
    ++m_FrameSerial;
    return true;
}

bool VKContext::SubmitAndPresent(u32 imageIndex) {
    if (!m_Recording || m_Swapchain == nullptr || m_Device == VK_NULL_HANDLE) {
        return false;
    }
    m_Recording = false;

    const u32 slotIndex = m_FrameSlot;
    FrameSlot& slot = m_Slots[slotIndex];

    if (!GS_VK_CHECK(vkEndCommandBuffer(slot.commandBuffer), "vkEndCommandBuffer")) {
        return false;
    }

    const VkSemaphore renderFinished = m_Swapchain->RenderFinishedSemaphore(imageIndex);
    if (renderFinished == VK_NULL_HANDLE) {
        GS_LOG_ERROR("Vulkan: 帧图像索引 {} 越界（交换链 {} 张）", imageIndex,
                     m_Swapchain->ImageCount());
        return false;
    }

    // 等待"图像可用"的语义要覆盖对交换链图像的首个写入阶段：
    //   - 直渲路径（默认 pass）：颜色输出（COLOR_ATTACHMENT_OUTPUT）；
    //   - 虚拟分辨率路径（VKPresenter）：清黑 + blit 都是 TRANSFER。
    // 两个阶段都列上，acquire 之后这两类工作都会等到图像真正可用再开始。
    VkPipelineStageFlags waitStage =
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.waitSemaphoreCount = 1;
    submitInfo.pWaitSemaphores = &slot.imageAvailable;
    submitInfo.pWaitDstStageMask = &waitStage;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &slot.commandBuffer;
    submitInfo.signalSemaphoreCount = 1;
    submitInfo.pSignalSemaphores = &renderFinished;

    // fence 在提交前才重置：之前一直保持 signaled，acquire 失败跳帧时下一帧不会死等。
    if (!GS_VK_CHECK(vkResetFences(m_Device, 1, &slot.inFlightFence), "vkResetFences")) {
        return false;
    }
    if (!GS_VK_CHECK(vkQueueSubmit(m_GraphicsQueue, 1, &submitInfo, slot.inFlightFence),
                     "vkQueueSubmit")) {
        // 提交失败但 fence 已被重置为 unsignaled：换一个新 fence，否则该槽下一次等待会永久阻塞。
        vkDestroyFence(m_Device, slot.inFlightFence, nullptr);
        slot.inFlightFence = VK_NULL_HANDLE;
        VkFenceCreateInfo fenceInfo{};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
        fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
        if (vkCreateFence(m_Device, &fenceInfo, nullptr, &slot.inFlightFence) != VK_SUCCESS) {
            GS_LOG_ERROR("Vulkan: 提交失败后重建 fence 失败，后续帧将无法继续");
        }
        return false;
    }

    VkSwapchainKHR swapchains[] = {m_Swapchain->Handle()};
    VkPresentInfoKHR presentInfo{};
    presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    presentInfo.waitSemaphoreCount = 1;
    presentInfo.pWaitSemaphores = &renderFinished;
    presentInfo.swapchainCount = 1;
    presentInfo.pSwapchains = swapchains;
    presentInfo.pImageIndices = &imageIndex;

    const VkResult presentResult = vkQueuePresentKHR(m_PresentQueue, &presentInfo);
    if (presentResult == VK_ERROR_OUT_OF_DATE_KHR || presentResult == VK_SUBOPTIMAL_KHR) {
        // 不在这里重建：只标脏，由 VKDevice 在下一帧开头统一重建（那里会先 vkDeviceWaitIdle）。
        m_SwapchainOutOfDate = true;
    } else if (presentResult != VK_SUCCESS) {
        GS_LOG_ERROR("Vulkan: vkQueuePresentKHR 失败: {} ({})", ResultName(presentResult),
                     static_cast<int>(presentResult));
    }

    m_LastSubmittedSlot = slotIndex;
    m_HasSubmitted = true;
    m_FrameSlot = (m_FrameSlot + 1) % kFramesInFlight;
    return true;
}

VkCommandBuffer VKContext::CommandBuffer() const noexcept {
    if (!m_Recording) {
        return VK_NULL_HANDLE;
    }
    return m_Slots[m_FrameSlot].commandBuffer;
}

VkSemaphore VKContext::ImageAvailableSemaphore() const noexcept {
    return m_Slots[m_FrameSlot].imageAvailable;
}

void VKContext::DeferDestroy(std::function<void()> destroy) {
    if (!destroy) {
        return;
    }
    if (m_Device == VK_NULL_HANDLE) {
        destroy();
        return;
    }
    if (m_Recording) {
        // 录制期间销毁：绑到当前帧槽，等该槽下一次 fence（覆盖本帧及之前全部提交）后执行。
        m_Slots[m_FrameSlot].deferred.push_back(std::move(destroy));
    } else if (m_HasSubmitted) {
        // 帧间销毁：最近提交的那一帧可能还在用它，绑到那个帧槽。
        m_Slots[m_LastSubmittedSlot].deferred.push_back(std::move(destroy));
    } else {
        // 还没提交过任何一帧：GPU 上没有任何工作引用它。
        destroy();
    }
}

bool VKContext::RecreateSwapchain(bool vsync) {
    if (m_Device == VK_NULL_HANDLE || m_Swapchain == nullptr || m_Window == nullptr) {
        return false;
    }
    const Extent2D windowSize = m_Window->Size();
    if (windowSize.IsEmpty()) {
        return false;
    }
    // 最小化 / 不可呈现期间，surface 的 currentExtent 会变成 0×0（而 SDL_GetWindowSize
    // 仍可能返回恢复尺寸）。此时不要销毁现有交换链、也不要打错误日志：静默跳帧，
    // 等窗口恢复（extent 非 0）后的下一帧再真正重建——否则每帧都会失败并刷屏。
    VkSurfaceCapabilitiesKHR caps{};
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(m_PhysicalDevice, m_Swapchain->Surface(),
                                                  &caps) == VK_SUCCESS &&
        (caps.currentExtent.width == 0 || caps.currentExtent.height == 0)) {
        return false;
    }
    // 重建会销毁旧交换链的视图/信号量：必须先让 GPU 与呈现引擎空闲。
    if (!GS_VK_CHECK(vkDeviceWaitIdle(m_Device), "vkDeviceWaitIdle")) {
        return false;
    }
    if (!m_Swapchain->Recreate(windowSize, vsync)) {
        return false;
    }
    ++m_SwapchainGeneration;
    m_SwapchainOutOfDate = false;
    GS_LOG_INFO("Vulkan: 交换链已重建 | 呈现模式 {} | {} 张 {} {}x{}",
                PresentModeName(m_Swapchain->PresentMode()), m_Swapchain->ImageCount(),
                FormatName(m_Swapchain->Format()), m_Swapchain->Extent().width,
                m_Swapchain->Extent().height);
    return true;
}

VKAPI_ATTR VkBool32 VKAPI_CALL VKContext::DebugCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT type,
    const VkDebugUtilsMessengerCallbackDataEXT* data, void* userData) {
    (void)type;
    (void)userData;
    const char* message =
        (data != nullptr && data->pMessage != nullptr) ? data->pMessage : "(null)";
    if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
        GS_LOG_ERROR("[VK validation] {}", message);
    } else if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0) {
        GS_LOG_WARN("[VK validation] {}", message);
    } else {
        GS_LOG_TRACE("[VK validation] {}", message);
    }
    // 永远返回 VK_FALSE：应用程序不主动中止触发校验错误的调用（失败由返回值处理）。
    return VK_FALSE;
}

} // namespace vk
} // namespace gs
