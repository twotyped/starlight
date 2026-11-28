#include <starlight/starlight.h>
#include "core/sl_internal.hpp"
#include "platform/win32/sl_win32window.hpp"
#include "core/api/vulkan/vk_types.hpp"
#include <algorithm>
#include <cstring>
#include <set>
#include <string>
#include <vector>

#if defined(_WIN32)
    #include <vulkan/vulkan_win32.h>
#endif

// Global Starlight internal state
static slInstance_t g_starlightInstance{};

static bool DispatchNativeEvent(
    starlight::Window* window,
    uint32_t message,
    uintptr_t wParam,
    intptr_t lParam
) {
    slEvent event{};
    event.Window = window->GetPublicHandle();

    switch (message) {
        case WM_QUIT:
        case WM_CLOSE:
            event.Type = SL_EVENT_CLOSE;
            break;

        case WM_SIZE:
            event.Type = SL_EVENT_RESIZE;
            event.resize.Width = LOWORD(lParam);
            event.resize.Height = HIWORD(lParam);
            break;

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            event.Type = SL_EVENT_KEY;
            event.key.Key = static_cast<uint32_t>(wParam);
            event.key.Pressed = true;
            break;

        case WM_KEYUP:
        case WM_SYSKEYUP:
            event.Type = SL_EVENT_KEY;
            event.key.Key = static_cast<uint32_t>(wParam);
            event.key.Pressed = false;
            break;

        default:
            return false;
    }

    if (g_starlightInstance.handleEvents) {
        return true;
    }

    if (!g_starlightInstance.eventCallback) {
        return false;
    }

    return g_starlightInstance.eventCallback(
        &event,
        g_starlightInstance.eventUserData
    );
}

// Vulkan translation helpers

static VkFormat ToVkFormat(slSurfaceFormat format) {
    switch (format) {
        case SL_SURFACE_FORMAT_RGBA8_UNORM: return VK_FORMAT_R8G8B8A8_UNORM;
        case SL_SURFACE_FORMAT_BGRA8_UNORM:
        default:                            return VK_FORMAT_B8G8R8A8_UNORM;
    }
}

static slSurfaceFormat FromVkFormat(VkFormat format) {
    return format == VK_FORMAT_R8G8B8A8_UNORM ? SL_SURFACE_FORMAT_RGBA8_UNORM : SL_SURFACE_FORMAT_BGRA8_UNORM;
}

static VkColorSpaceKHR ToVkColorSpace(slColorSpace colorSpace) {
    switch (colorSpace) {
        case SL_COLOR_SPACE_SRGB_LINEAR:   return VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
        case SL_COLOR_SPACE_DISPLAY_P3:    return VK_COLOR_SPACE_DISPLAY_P3_NONLINEAR_EXT;
        case SL_COLOR_SPACE_HDR10_ST2084:  return VK_COLOR_SPACE_HDR10_ST2084_EXT;
        case SL_COLOR_SPACE_SCRGB_LINEAR:  return VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
        case SL_COLOR_SPACE_SRGB_NONLINEAR:
        default:                           return VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    }
}

static VkPresentModeKHR ToVkPresentMode(slPresentMode presentMode) {
    // SL_PRESENT_MODE_TRIPLE_BUFFER and SL_PRESENT_MODE_MAILBOX share the same value.
    if (presentMode == SL_PRESENT_MODE_IMMEDIATE) {
        return VK_PRESENT_MODE_IMMEDIATE_KHR;
    }
    if (presentMode == SL_PRESENT_MODE_MAILBOX) {
        return VK_PRESENT_MODE_MAILBOX_KHR;
    }
    return VK_PRESENT_MODE_FIFO_KHR;
}

// Resolves the Vulkan surface backing a window, or VK_NULL_HANDLE if the
// window has no surface (e.g. a non-Vulkan window instance).
static VkSurfaceKHR GetWindowVulkanSurface(slWindow window, VkInstance* pOutInstance = nullptr) {
    if (pOutInstance) {
        *pOutInstance = VK_NULL_HANDLE;
    }

    if (!window || !window->internalWindow) {
        return VK_NULL_HANDLE;
    }

    slWindowSurface surface = window->internalWindow->GetSurfaceBuffer();
    if (surface && surface->pSurfaceData) {
        auto* vkSurfaceData = static_cast<VulkanSurfaceData*>(surface->pSurfaceData);
        if (pOutInstance) {
            *pOutInstance = vkSurfaceData->instance;
        }
        return vkSurfaceData->handle;
    }

    // Fall back to the surface tracked on the owning window instance.
    if (!window->parentInstance) {
        return VK_NULL_HANDLE;
    }

    auto* vkCtx = static_cast<vkWindowInstanceState*>(window->parentInstance->pApiContext);
    if (!vkCtx) {
        return VK_NULL_HANDLE;
    }

    if (pOutInstance) {
        *pOutInstance = vkCtx->context.instance;
    }
    return vkCtx->surface.surface;
}

// Destroys the native Vulkan surface owned by a window. The CPU-side
// slWindowSurface_t is owned by the window itself and is freed with it.
static void ReleaseWindowSurface(slWindowInstance instance, starlight::Window* window) {
    if (!window) {
        return;
    }

    slWindowSurface surface = window->GetSurfaceBuffer();
    if (!surface) {
        return;
    }

    if (surface->pSurfaceData) {
        auto* vkSurfaceData = static_cast<VulkanSurfaceData*>(surface->pSurfaceData);
        if (vkSurfaceData->handle != VK_NULL_HANDLE && vkSurfaceData->instance != VK_NULL_HANDLE) {
            vkDestroySurfaceKHR(vkSurfaceData->instance, vkSurfaceData->handle, nullptr);
        }
        delete vkSurfaceData;
        surface->pSurfaceData = nullptr;
    }

    surface->parentWindow = nullptr;

    if (instance) {
        auto* vkCtx = static_cast<vkWindowInstanceState*>(instance->pApiContext);
        if (vkCtx && vkCtx->surface.parentWindow == window->GetPublicHandle()) {
            vkCtx->surface.surface = VK_NULL_HANDLE;
            vkCtx->surface.parentWindow = nullptr;
        }
    }
}

extern "C" {

SL_API slResult slInit(const slInitializationDesc* pDesc) {
    if (g_starlightInstance.initialized) {
        return SL_SUCCESS; // Already initialized
    }

    if (!pDesc) {
        g_starlightInstance.enabledApis = SL_GRAPHICS_API_ALL;
        g_starlightInstance.handleEvents = false;
        g_starlightInstance.eventCallback = nullptr;
        g_starlightInstance.eventUserData = nullptr;
    } else if (pDesc->sType == SL_STRUCT_TYPE_NONE) {
        g_starlightInstance.enabledApis = pDesc->GraphicsApi;
        g_starlightInstance.handleEvents = pDesc->HandleEvents;
        g_starlightInstance.eventCallback = pDesc->EventCallback;
        g_starlightInstance.eventUserData = pDesc->EventUserData;
    } else {
        if (pDesc->sType != SL_STRUCT_TYPE_INIT_DESC) {
            return SL_ERROR_INVALID_PARAMETER;
        }

        g_starlightInstance.enabledApis = SL_GRAPHICS_API_ALL;
        g_starlightInstance.handleEvents = false;
        g_starlightInstance.eventCallback = nullptr;
        g_starlightInstance.eventUserData = nullptr;

#if defined(_WIN32) || defined(_WIN64)
        g_starlightInstance.enabledApis = SL_GRAPHICS_API_WINDOWS;
#endif

        if (pDesc->DefinedFields & SL_INIT_DESC_GRAPHICS_API_BIT) {
            g_starlightInstance.enabledApis = pDesc->GraphicsApi;
        }
        if (pDesc->DefinedFields & SL_INIT_DESC_HANDLE_EVENTS_BIT) {
            g_starlightInstance.handleEvents = pDesc->HandleEvents;
        }
        if (pDesc->DefinedFields & SL_INIT_DESC_EVENT_CALLBACK_BIT) {
            g_starlightInstance.eventCallback = pDesc->EventCallback;
            g_starlightInstance.eventUserData = pDesc->EventUserData;
        }
    }

    g_starlightInstance.initialized = true;
    return SL_SUCCESS;
}

SL_API void slShutdown(void) {
    g_starlightInstance.initialized = false;
}

SL_API slResult slCreateWindowInstance(const slWindowInstanceDesc* pDesc, slWindowInstance* pOutInstance) {
    if (!g_starlightInstance.initialized || !pDesc || !pOutInstance) {
        return SL_ERROR_INVALID_PARAMETER;
    }

    if (pDesc->sType != SL_STRUCT_TYPE_WINDOW_INSTANCE_DESC) {
        return SL_ERROR_INVALID_PARAMETER;
    }

    auto instance = new slWindowInstance_t();
    instance->appName = pDesc->ApplicationName ? pDesc->ApplicationName : "Starlight Application";
    instance->appVersion = pDesc->ApplicationVersion;
    instance->width = pDesc->Width;
    instance->height = pDesc->Height;
    instance->resizableWindow = pDesc->ResizableWindow;
    instance->selectedApi = pDesc->graphicsApi;
    instance->pApiContext = nullptr;

    if (pDesc->graphicsApi == SL_GRAPHICS_API_VULKAN) { // Vulkan enabled, initialize it.
        auto* vkCtx = new vkWindowInstanceState();
        instance->pApiContext = vkCtx;

        VkApplicationInfo appInfo{VK_STRUCTURE_TYPE_APPLICATION_INFO};
        appInfo.pApplicationName = instance->appName.c_str();
        appInfo.applicationVersion = instance->appVersion; // same versioning structure
        appInfo.pEngineName = pDesc->vk.EngineName ? pDesc->vk.EngineName : "No Engine";
        appInfo.engineVersion = pDesc->vk.EngineVersion ? pDesc->vk.EngineVersion : VK_MAKE_VERSION(0, 0, 0);
        appInfo.apiVersion = pDesc->vk.ApiVersion ? pDesc->vk.ApiVersion : VK_API_VERSION_1_3;

        VkInstanceCreateInfo createInfo{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
        createInfo.pApplicationInfo = &appInfo;

        // Collect the application's requested extensions plus the ones Starlight
        // needs to create a surface for the window system.
        std::vector<const char*> extensions;
        for (uint32_t i = 0; i < pDesc->vk.EnabledExtensionCount; ++i) {
            if (pDesc->vk.ppEnabledExtensionNames && pDesc->vk.ppEnabledExtensionNames[i]) {
                extensions.push_back(pDesc->vk.ppEnabledExtensionNames[i]);
            }
        }

        if (pDesc->vk.IncludeStarlightWindowExtensions) {
            extensions.push_back(VK_KHR_SURFACE_EXTENSION_NAME);
#if defined(_WIN32)
            extensions.push_back(VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
#endif
        }

        // Remove duplicates while preserving order, since enabling an extension twice is invalid.
        std::vector<const char*> uniqueExtensions;
        std::set<std::string> seenExtensions;
        for (const char* extension : extensions) {
            if (seenExtensions.insert(extension).second) {
                uniqueExtensions.push_back(extension);
            }
        }

        createInfo.enabledExtensionCount = static_cast<uint32_t>(uniqueExtensions.size());
        createInfo.ppEnabledExtensionNames = uniqueExtensions.empty() ? nullptr : uniqueExtensions.data();

        createInfo.enabledLayerCount = pDesc->vk.EnabledLayerCount;
        createInfo.ppEnabledLayerNames = pDesc->vk.ppEnabledLayerNames;

        if (vkCreateInstance(&createInfo, nullptr, &vkCtx->context.instance) != VK_SUCCESS) {
            delete vkCtx;
            delete instance;
            return SL_ERROR_WINSTANCE_INITIALIZATION_FAILED;
        }

    }

    g_starlightInstance.instances.push_back(instance);
    *pOutInstance = instance;
    return SL_SUCCESS;
}

SL_API void slDestroyWindowInstance(slWindowInstance instance) {
    if (!instance) {
        return;
    }

    // Release any surfaces still owned by live windows before tearing down the instance.
    for (const auto& window : instance->windows) {
        ReleaseWindowSurface(instance, window.get());
    }
    instance->windows.clear();

    auto* vkCtx = static_cast<vkWindowInstanceState*>(instance->pApiContext);
    if (vkCtx) {
        if (vkCtx->context.instance != VK_NULL_HANDLE) {
            vkDestroyInstance(vkCtx->context.instance, nullptr);
            vkCtx->context.instance = VK_NULL_HANDLE;
        }

        delete vkCtx;
        instance->pApiContext = nullptr;
    }

    auto it = std::find(g_starlightInstance.instances.begin(), g_starlightInstance.instances.end(), instance);
    if (it != g_starlightInstance.instances.end()) {
        g_starlightInstance.instances.erase(it);
    }

    delete instance;
}

SL_API slResult slCreateWindow(slWindowInstance instance, slLogicalDevice device, slWindow* pOutWindow, const slWindowSurfaceDesc* pSurfaceDesc) {
    if (!instance || !pOutWindow) {
        return SL_ERROR_INVALID_PARAMETER;
    }

    if (pSurfaceDesc && pSurfaceDesc->sType != SL_STRUCT_TYPE_WINDOW_SURFACE_DESC) {
        return SL_ERROR_INVALID_PARAMETER;
    }

    auto nativeWindow = std::make_unique<starlight::Win32Window>();

    slWindowInstanceDesc desc{};
    desc.sType = SL_STRUCT_TYPE_WINDOW_INSTANCE_DESC;
    desc.ApplicationName = instance->appName.c_str();
    desc.Width = instance->width;
    desc.Height = instance->height;
    desc.ResizableWindow = instance->resizableWindow;

    slWindowSurface surface = nullptr;
    if (pSurfaceDesc) {
        surface = new slWindowSurface_t();
        surface->sType = pSurfaceDesc->sType;
        surface->pNext = pSurfaceDesc->pNext;
        surface->format = pSurfaceDesc->RequestedFormat;
        surface->colorSpace = pSurfaceDesc->RequestedColorSpace;
    }

    // The native window takes ownership of the CPU-side surface descriptor; it
    // is freed again by the window destructor.
    if (!nativeWindow->Initialize(desc, surface)) {
        return SL_ERROR_INITIALIZATION_FAILED;
    }

    auto windowHandle = new slWindow_t();
    windowHandle->internalWindow = nativeWindow.get();
    windowHandle->parentInstance = instance;
    nativeWindow->SetPublicHandle(windowHandle);

    // Create the native Vulkan surface for the window, if this instance owns a
    // Vulkan context. The surface is what the logical device and swapchain bind to.
    auto* vkCtx = static_cast<vkWindowInstanceState*>(instance->pApiContext);
    if (surface && vkCtx && vkCtx->context.instance != VK_NULL_HANDLE) {
        VkSurfaceKHR vkSurface = VK_NULL_HANDLE;
#if defined(_WIN32)
        vkSurface = starlight::CreateVulkanSurface(vkCtx->context.instance, nativeWindow->GetNativeHandle());
#endif

        if (vkSurface == VK_NULL_HANDLE) {
            // Abandoning: the unique_ptr destroys the HWND and the CPU surface descriptor.
            delete windowHandle;
            return SL_ERROR_INITIALIZATION_FAILED;
        }

        auto* surfaceData = new VulkanSurfaceData();
        surfaceData->instance = vkCtx->context.instance;
        surfaceData->handle = vkSurface;
        surface->pSurfaceData = surfaceData;
        surface->parentWindow = windowHandle;

        vkCtx->surface.surface = vkSurface;
        vkCtx->surface.parentWindow = windowHandle;
    }

    if (device) {
        instance->activeLogicalDevice = device;
    }

    instance->windows.push_back(std::move(nativeWindow));

    *pOutWindow = windowHandle;
    return SL_SUCCESS;
}

SL_API void slDestroyWindow(slWindow window) {
    if (!window) {
        return;
    }

    slWindowInstance instance = window->parentInstance;
    starlight::Window* internalWindow = window->internalWindow;

    if (internalWindow) {
        // Destroy the Vulkan surface while its instance is still alive.
        ReleaseWindowSurface(instance, internalWindow);

        if (instance) {
            auto& windows = instance->windows;
            auto it = std::find_if(windows.begin(), windows.end(),
                [internalWindow](const std::unique_ptr<starlight::Window>& owned) {
                    return owned.get() == internalWindow;
                });

            if (it != windows.end()) {
                windows.erase(it); // Destroys the native window and its CPU surface descriptor
            }
        }

        window->internalWindow = nullptr;
    }

    delete window;
}

SL_API bool slWindowShouldClose(slWindow window) {
    if (!window || !window->internalWindow) {
        return true;
    }
    return window->internalWindow->ShouldClose();
}


SL_API slResult slEnumeratePhysicalDevices(slWindowInstance instance, uint32_t* pCount, slPhysicalDevice* pOutDevices) {
    if (!g_starlightInstance.initialized || !instance || !pCount) {
        return SL_ERROR_INVALID_PARAMETER;
    }

    auto* vkCtx = static_cast<vkWindowInstanceState*>(instance->pApiContext);
    if (!vkCtx || vkCtx->context.instance == VK_NULL_HANDLE) {
        return SL_ERROR_WINSTANCE_INVALID_CONTEXT;
    }

    uint32_t vkDeviceCount = 0;
    if (vkEnumeratePhysicalDevices(vkCtx->context.instance, &vkDeviceCount, nullptr) != VK_SUCCESS) {
        return SL_ERROR_PHYSICAL_DEVICE_ENUMERATION_FAILED;
    }

    if (pOutDevices == nullptr) {
        *pCount = vkDeviceCount;
        return SL_SUCCESS;
    }

    std::vector<VkPhysicalDevice> vkDevices(vkDeviceCount);
    if (vkEnumeratePhysicalDevices(vkCtx->context.instance, &vkDeviceCount, vkDevices.data()) != VK_SUCCESS) {
        return SL_ERROR_PHYSICAL_DEVICE_ENUMERATION_FAILED;
    }

    uint32_t devicesToCopy = (*pCount < vkDeviceCount) ? *pCount : vkDeviceCount;
    for (uint32_t i = 0; i < devicesToCopy; ++i) {
        // Query hardware metrics natively
        VkPhysicalDeviceProperties properties;
        vkGetPhysicalDeviceProperties(vkDevices[i], &properties);

        VkPhysicalDeviceFeatures features;
        vkGetPhysicalDeviceFeatures(vkDevices[i], &features);

        // 2. Allocate the public-facing C wrapper node
        auto* outGpu = new slPhysicalDevice_t();
        outGpu->deviceName = properties.deviceName;
        outGpu->vendorID = properties.vendorID;
        outGpu->deviceID = properties.deviceID;
        outGpu->isDiscreteGPU = (properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU);

        // 3. Allocate our private backend data struct and map it to the void* slot!
        auto* vkGpuData = new VulkanPhysicalDeviceData();
        vkGpuData->handle = vkDevices[i];
        vkGpuData->properties = properties;
        vkGpuData->features = features;

        outGpu->pNativeDeviceHandle = vkGpuData; 

        pOutDevices[i] = outGpu;
    }

    *pCount = devicesToCopy;
    return SL_SUCCESS;
}

SL_API slResult slGetPhysicalDeviceProperties(slPhysicalDevice device, slPhysicalDeviceProperties* pProperties) {
    if (!device || !pProperties) {
        return SL_ERROR_INVALID_PARAMETER;
    }

    memset(pProperties, 0, sizeof(slPhysicalDeviceProperties));

    strncpy(pProperties->DeviceName, device->deviceName.c_str(), sizeof(pProperties->DeviceName) - 1);
    
    pProperties->VendorID = device->vendorID;
    pProperties->DeviceID = device->deviceID;
    
    if (device->isDiscreteGPU) {
        pProperties->DeviceType = SL_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    } else {
        // TODO: Expand internal slPhysicalDevice_t to track details precisely
        pProperties->DeviceType = SL_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    }

    // TODO: Map over memory tracking metrics
    pProperties->DedicatedVideoMemory = 0; 

    return SL_SUCCESS;
}

SL_API slResult slCreateLogicalDevice(slWindowInstance instance, const slLogicalDeviceDesc* pDeviceDesc, slLogicalDevice* pOutDevice) {
    if (!g_starlightInstance.initialized || !instance || !pDeviceDesc || !pDeviceDesc->physicalDevice || !pOutDevice) {
        return SL_ERROR_INVALID_PARAMETER;
    }

    auto* vkCtx = static_cast<vkWindowInstanceState*>(instance->pApiContext);
    if (!vkCtx || vkCtx->context.instance == VK_NULL_HANDLE) {
        return SL_ERROR_WINSTANCE_INVALID_CONTEXT;
    }

    auto* vkGpuData = static_cast<VulkanPhysicalDeviceData*>(pDeviceDesc->physicalDevice->pNativeDeviceHandle);
    if (!vkGpuData || vkGpuData->handle == VK_NULL_HANDLE) {
        return SL_ERROR_INVALID_PARAMETER;
    }
    VkPhysicalDevice physicalDevice = vkGpuData->handle;

    // A device that will present to a window cannot function without swapchain support.
    uint32_t availableExtensionCount = 0;
    if (vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &availableExtensionCount, nullptr) != VK_SUCCESS) {
        return SL_ERROR_LOGICAL_DEVICE_CREATION_FAILED;
    }

    std::vector<VkExtensionProperties> availableExtensions(availableExtensionCount);
    vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &availableExtensionCount, availableExtensions.data());

    bool swapchainSupported = false;
    for (const auto& extension : availableExtensions) {
        if (std::strcmp(extension.extensionName, VK_KHR_SWAPCHAIN_EXTENSION_NAME) == 0) {
            swapchainSupported = true;
            break;
        }
    }

    if (!swapchainSupported) {
        return SL_ERROR_LOGICAL_DEVICE_CREATION_FAILED;
    }

    uint32_t queueFamilyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &queueFamilyCount, nullptr);
    std::vector<VkQueueFamilyProperties> queueFamilies(queueFamilyCount);
    vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &queueFamilyCount, queueFamilies.data());

    uint32_t graphicsQueueFamilyIndex = UINT32_MAX;
    uint32_t presentQueueFamilyIndex = UINT32_MAX;
    const VkSurfaceKHR surface = vkCtx->surface.surface;

    for (uint32_t i = 0; i < queueFamilyCount; ++i) {
        if (graphicsQueueFamilyIndex == UINT32_MAX && (queueFamilies[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
            graphicsQueueFamilyIndex = i;
        }

        // Presentation support can only be queried once the window has a surface.
        if (surface != VK_NULL_HANDLE && presentQueueFamilyIndex == UINT32_MAX) {
            VkBool32 presentSupport = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(physicalDevice, i, surface, &presentSupport);
            if (presentSupport) {
                presentQueueFamilyIndex = i;
            }
        }

        if (graphicsQueueFamilyIndex != UINT32_MAX && presentQueueFamilyIndex != UINT32_MAX) {
            break; // Found matching queues
        }
    }

    if (graphicsQueueFamilyIndex == UINT32_MAX) {
        return SL_ERROR_LOGICAL_DEVICE_CREATION_FAILED;
    }

    if (presentQueueFamilyIndex == UINT32_MAX) {
        // No surface exists yet (the window has not been created), so presentation
        // support cannot be queried. Assume the graphics family can present; the
        // swapchain validates this once a surface exists.
        presentQueueFamilyIndex = graphicsQueueFamilyIndex;
    }

    // Setup queue creation structures
    std::vector<VkDeviceQueueCreateInfo> queueCreateInfos;
    std::set<uint32_t> uniqueQueueFamilies = { graphicsQueueFamilyIndex, presentQueueFamilyIndex };
    float queuePriority = 1.0f;

    for (uint32_t queueFamily : uniqueQueueFamilies) {
        VkDeviceQueueCreateInfo queueCreateInfo{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        queueCreateInfo.queueFamilyIndex = queueFamily;
        queueCreateInfo.queueCount = 1;
        queueCreateInfo.pQueuePriorities = &queuePriority;
        queueCreateInfos.push_back(queueCreateInfo);
    }

    // Handle Modern Pathways: Vulkan 1.3 Dynamic Rendering Toggle.
    // Only enable the feature when the physical device actually supports it,
    // otherwise device creation would fail with VK_ERROR_FEATURE_NOT_PRESENT.
    VkPhysicalDeviceDynamicRenderingFeatures dynamicRenderingFeatures{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES};
    bool dynamicRenderingSupported = false;
    if (pDeviceDesc->EnableDynamicRendering) {
        VkPhysicalDeviceFeatures2 features2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
        features2.pNext = &dynamicRenderingFeatures;
        vkGetPhysicalDeviceFeatures2(physicalDevice, &features2);
        dynamicRenderingSupported = (dynamicRenderingFeatures.dynamicRendering == VK_TRUE);
    }

    // Build Logical Device Configuration
    VkDeviceCreateInfo createInfo{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    createInfo.queueCreateInfoCount = static_cast<uint32_t>(queueCreateInfos.size());
    createInfo.pQueueCreateInfos = queueCreateInfos.data();

    // Standard device extensions required for swapchain presentation
    std::vector<const char*> deviceExtensions = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    createInfo.enabledExtensionCount = static_cast<uint32_t>(deviceExtensions.size());
    createInfo.ppEnabledExtensionNames = deviceExtensions.data();

    if (dynamicRenderingSupported) {
        dynamicRenderingFeatures.dynamicRendering = VK_TRUE;
        createInfo.pNext = &dynamicRenderingFeatures; // Chain modern feature activation rules
    }

    auto* outDevice = new slLogicalDevice_t();
    outDevice->physicalDevice = pDeviceDesc->physicalDevice;
    outDevice->dynamicRenderingEnabled = dynamicRenderingSupported;
    outDevice->parentInstance = instance;

    auto* vkDeviceData = new VulkanLogicalDeviceData();
    vkDeviceData->graphicsQueueFamilyIndex = graphicsQueueFamilyIndex;
    vkDeviceData->presentQueueFamilyIndex = presentQueueFamilyIndex;
    outDevice->pDeviceData = vkDeviceData;

    // Instantiate the Hardware Device
    if (vkCreateDevice(physicalDevice, &createInfo, nullptr, &vkDeviceData->logicalDevice) != VK_SUCCESS) {
        delete vkDeviceData;
        delete outDevice;
        return SL_ERROR_LOGICAL_DEVICE_CREATION_FAILED;
    }

    // Cache the execution queues directly for your render cycles
    vkGetDeviceQueue(vkDeviceData->logicalDevice, graphicsQueueFamilyIndex, 0, &vkDeviceData->graphicsQueue);
    vkGetDeviceQueue(vkDeviceData->logicalDevice, presentQueueFamilyIndex, 0, &vkDeviceData->presentQueue);

    // Keep the instance context in sync so other subsystems can find the live device.
    vkCtx->context.logicalDevice = vkDeviceData->logicalDevice;
    vkCtx->context.graphicsQueue = vkDeviceData->graphicsQueue;
    vkCtx->context.presentQueue = vkDeviceData->presentQueue;
    vkCtx->dynamicRendering = dynamicRenderingSupported;
    instance->activeLogicalDevice = outDevice;

    *pOutDevice = outDevice;

    return SL_SUCCESS;
}

SL_API void slDestroyLogicalDevice(slLogicalDevice device) {
    if (!device) return;

    if (device->pDeviceData) {
        auto* vkDeviceData = static_cast<VulkanLogicalDeviceData*>(device->pDeviceData);

        if (vkDeviceData->logicalDevice != VK_NULL_HANDLE) {
            // Force the CPU to block until the GPU finishes all active command queues
            vkDeviceWaitIdle(vkDeviceData->logicalDevice);

            // Destroy the logical hardware device connection
            vkDestroyDevice(vkDeviceData->logicalDevice, nullptr);
        }

        if (device->parentInstance) {
            auto* vkCtx = static_cast<vkWindowInstanceState*>(device->parentInstance->pApiContext);
            if (vkCtx && vkCtx->context.logicalDevice == vkDeviceData->logicalDevice) {
                vkCtx->context.logicalDevice = VK_NULL_HANDLE;
                vkCtx->context.graphicsQueue = VK_NULL_HANDLE;
                vkCtx->context.presentQueue = VK_NULL_HANDLE;
            }

            if (device->parentInstance->activeLogicalDevice == device) {
                device->parentInstance->activeLogicalDevice = nullptr;
            }
        }

        delete vkDeviceData;
    }

    delete device;
}

SL_API slResult slCreateSwapchain(slLogicalDevice device, const slSwapchainDesc* pDesc, slSwapchain* pOutSwapchain) {
    if (!g_starlightInstance.initialized || !device || !pDesc || !pDesc->targetWindow || !pOutSwapchain) {
        return SL_ERROR_INVALID_PARAMETER;
    }

    // 1. Unpack our core logical device handles
    auto* vkDeviceData = static_cast<VulkanLogicalDeviceData*>(device->pDeviceData);
    auto* vkGpuData = device->physicalDevice
        ? static_cast<VulkanPhysicalDeviceData*>(device->physicalDevice->pNativeDeviceHandle)
        : nullptr;

    if (!vkDeviceData || !vkGpuData || vkDeviceData->logicalDevice == VK_NULL_HANDLE) {
        return SL_ERROR_INVALID_PARAMETER;
    }

    // 2. Grab the VkSurfaceKHR backing the target window
    slWindow targetWindow = pDesc->targetWindow;
    VkSurfaceKHR surface = GetWindowVulkanSurface(targetWindow);
    if (surface == VK_NULL_HANDLE) {
        return SL_ERROR_WINSTANCE_INVALID_CONTEXT;
    }

    // The device may have been created before the window existed, in which case
    // its present family was assumed. Verify that the surface is actually presentable.
    VkBool32 presentSupported = VK_FALSE;
    vkGetPhysicalDeviceSurfaceSupportKHR(vkGpuData->handle, vkDeviceData->presentQueueFamilyIndex, surface, &presentSupported);
    if (!presentSupported) {
        return SL_ERROR_SWAPCHAIN_CREATION_FAILED;
    }

    // 3. Query Surface Capabilities to choose optimal sizing boundaries
    VkSurfaceCapabilitiesKHR capabilities{};
    if (vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vkGpuData->handle, surface, &capabilities) != VK_SUCCESS) {
        return SL_ERROR_SWAPCHAIN_CREATION_FAILED;
    }

    VkExtent2D swapchainExtent = capabilities.currentExtent;
    // If the system sets extent to UINT32_MAX, it means match the window coordinates
    if (swapchainExtent.width == UINT32_MAX || swapchainExtent.height == UINT32_MAX) {
        uint32_t windowWidth = targetWindow->internalWindow
            ? targetWindow->internalWindow->GetWidth()
            : targetWindow->parentInstance->width;
        uint32_t windowHeight = targetWindow->internalWindow
            ? targetWindow->internalWindow->GetHeight()
            : targetWindow->parentInstance->height;

        swapchainExtent.width = std::clamp(windowWidth, capabilities.minImageExtent.width, capabilities.maxImageExtent.width);
        swapchainExtent.height = std::clamp(windowHeight, capabilities.minImageExtent.height, capabilities.maxImageExtent.height);
    }

    // Determine target buffering constraints
    uint32_t imageCount = pDesc->BufferCount > 0 ? pDesc->BufferCount : capabilities.minImageCount + 1;
    if (capabilities.maxImageCount > 0 && imageCount > capabilities.maxImageCount) {
        imageCount = capabilities.maxImageCount;
    }
    if (imageCount < capabilities.minImageCount) {
        imageCount = capabilities.minImageCount;
    }

    // 4. Choose the closest supported surface format to the one requested by the window
    uint32_t formatCount = 0;
    if (vkGetPhysicalDeviceSurfaceFormatsKHR(vkGpuData->handle, surface, &formatCount, nullptr) != VK_SUCCESS || formatCount == 0) {
        return SL_ERROR_SWAPCHAIN_CREATION_FAILED;
    }

    std::vector<VkSurfaceFormatKHR> availableFormats(formatCount);
    if (vkGetPhysicalDeviceSurfaceFormatsKHR(vkGpuData->handle, surface, &formatCount, availableFormats.data()) != VK_SUCCESS) {
        return SL_ERROR_SWAPCHAIN_CREATION_FAILED;
    }

    slWindowSurface surfaceBuffer = targetWindow->internalWindow
        ? targetWindow->internalWindow->GetSurfaceBuffer()
        : nullptr;

    const slSurfaceFormat requestedFormat = surfaceBuffer ? surfaceBuffer->format : SL_SURFACE_FORMAT_BGRA8_UNORM;
    const slColorSpace requestedColorSpace = surfaceBuffer ? surfaceBuffer->colorSpace : SL_COLOR_SPACE_SRGB_NONLINEAR;

    const VkFormat desiredFormat = ToVkFormat(requestedFormat);
    const VkColorSpaceKHR desiredColorSpace = ToVkColorSpace(requestedColorSpace);

    VkSurfaceFormatKHR surfaceFormat = availableFormats[0];
    bool formatFound = false;

    // Exact match first
    for (const auto& available : availableFormats) {
        if (available.format == desiredFormat && available.colorSpace == desiredColorSpace) {
            surfaceFormat = available;
            formatFound = true;
            break;
        }
    }

    // Same format, standard sRGB: what virtually every Windows surface supports
    if (!formatFound) {
        for (const auto& available : availableFormats) {
            if ((available.format == desiredFormat || available.format == VK_FORMAT_UNDEFINED) &&
                available.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
                surfaceFormat = available;
                formatFound = true;
                break;
            }
        }
    }

    // Same format, any color space
    if (!formatFound) {
        for (const auto& available : availableFormats) {
            if (available.format == desiredFormat || available.format == VK_FORMAT_UNDEFINED) {
                surfaceFormat = available;
                formatFound = true;
                break;
            }
        }
    }

    // VK_FORMAT_UNDEFINED means the surface accepts any format
    if (surfaceFormat.format == VK_FORMAT_UNDEFINED) {
        surfaceFormat.format = desiredFormat;
    }

    // 5. Select a supported present mode, falling back to FIFO (always supported)
    VkPresentModeKHR presentMode = ToVkPresentMode(pDesc->PresentMode);
    uint32_t presentModeCount = 0;
    if (vkGetPhysicalDeviceSurfacePresentModesKHR(vkGpuData->handle, surface, &presentModeCount, nullptr) == VK_SUCCESS &&
        presentModeCount > 0) {
        std::vector<VkPresentModeKHR> availablePresentModes(presentModeCount);
        if (vkGetPhysicalDeviceSurfacePresentModesKHR(vkGpuData->handle, surface, &presentModeCount, availablePresentModes.data()) == VK_SUCCESS) {
            if (std::find(availablePresentModes.begin(), availablePresentModes.end(), presentMode) == availablePresentModes.end()) {
                presentMode = VK_PRESENT_MODE_FIFO_KHR;
            }
        }
    } else {
        presentMode = VK_PRESENT_MODE_FIFO_KHR;
    }

    // 6. Pick a composite alpha mode the surface supports
    VkCompositeAlphaFlagBitsKHR compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(capabilities.supportedCompositeAlpha & compositeAlpha)) {
        const VkCompositeAlphaFlagBitsKHR candidates[] = {
            VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR,
            VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
            VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR
        };

        for (VkCompositeAlphaFlagBitsKHR candidate : candidates) {
            if (capabilities.supportedCompositeAlpha & candidate) {
                compositeAlpha = candidate;
                break;
            }
        }
    }

    // 7. Populate standard Vulkan Swapchain Creation Structures
    VkSwapchainCreateInfoKHR createInfo{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    createInfo.surface = surface;
    createInfo.minImageCount = imageCount;
    createInfo.imageFormat = surfaceFormat.format;
    createInfo.imageColorSpace = surfaceFormat.colorSpace;
    createInfo.imageExtent = swapchainExtent;
    createInfo.imageArrayLayers = 1;
    createInfo.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) {
        createInfo.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    }

    // Handle concurrent execution if presentation and graphics queues differ
    uint32_t queueFamilyIndices[] = { vkDeviceData->graphicsQueueFamilyIndex, vkDeviceData->presentQueueFamilyIndex };
    if (vkDeviceData->graphicsQueueFamilyIndex != vkDeviceData->presentQueueFamilyIndex) {
        createInfo.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        createInfo.queueFamilyIndexCount = 2;
        createInfo.pQueueFamilyIndices = queueFamilyIndices;
    } else {
        createInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }

    createInfo.preTransform = capabilities.currentTransform;
    createInfo.compositeAlpha = compositeAlpha;
    createInfo.presentMode = presentMode;
    createInfo.clipped = VK_TRUE;
    createInfo.oldSwapchain = VK_NULL_HANDLE;

    // 8. Allocate our wrapper node
    auto* outSwapchain = new slSwapchain_t();
    outSwapchain->targetWindow = targetWindow;
    outSwapchain->width = swapchainExtent.width;
    outSwapchain->height = swapchainExtent.height;
    outSwapchain->format = FromVkFormat(surfaceFormat.format);
    outSwapchain->colorSpace = requestedColorSpace;

    auto* vkSwapchainData = new VulkanSwapchainData();
    vkSwapchainData->logicalDevice = vkDeviceData->logicalDevice;
    vkSwapchainData->format = surfaceFormat.format;
    vkSwapchainData->colorSpace = surfaceFormat.colorSpace;
    vkSwapchainData->extent = swapchainExtent;
    vkSwapchainData->presentMode = presentMode;
    vkSwapchainData->imageCount = imageCount;
    outSwapchain->pSwapchainData = vkSwapchainData;

    if (vkCreateSwapchainKHR(vkDeviceData->logicalDevice, &createInfo, nullptr, &vkSwapchainData->handle) != VK_SUCCESS) {
        delete vkSwapchainData;
        delete outSwapchain;
        return SL_ERROR_SWAPCHAIN_CREATION_FAILED;
    }

    // 9. Extract the Swapchain Images
    uint32_t actualImageCount = 0;
    if (vkGetSwapchainImagesKHR(vkDeviceData->logicalDevice, vkSwapchainData->handle, &actualImageCount, nullptr) != VK_SUCCESS ||
        actualImageCount == 0) {
        vkDestroySwapchainKHR(vkDeviceData->logicalDevice, vkSwapchainData->handle, nullptr);
        delete vkSwapchainData;
        delete outSwapchain;
        return SL_ERROR_SWAPCHAIN_CREATION_FAILED;
    }

    vkSwapchainData->images.resize(actualImageCount);
    if (vkGetSwapchainImagesKHR(vkDeviceData->logicalDevice, vkSwapchainData->handle, &actualImageCount, vkSwapchainData->images.data()) != VK_SUCCESS) {
        vkDestroySwapchainKHR(vkDeviceData->logicalDevice, vkSwapchainData->handle, nullptr);
        delete vkSwapchainData;
        delete outSwapchain;
        return SL_ERROR_SWAPCHAIN_CREATION_FAILED;
    }

    vkSwapchainData->imageCount = actualImageCount;
    vkSwapchainData->images.resize(actualImageCount);

    // 10. Create an image view for every swapchain image
    vkSwapchainData->imageViews.assign(actualImageCount, VK_NULL_HANDLE);
    for (uint32_t i = 0; i < actualImageCount; ++i) {
        VkImageViewCreateInfo viewInfo{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        viewInfo.image = vkSwapchainData->images[i];
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = surfaceFormat.format;
        viewInfo.components.r = VK_COMPONENT_SWIZZLE_IDENTITY;
        viewInfo.components.g = VK_COMPONENT_SWIZZLE_IDENTITY;
        viewInfo.components.b = VK_COMPONENT_SWIZZLE_IDENTITY;
        viewInfo.components.a = VK_COMPONENT_SWIZZLE_IDENTITY;
        viewInfo.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        viewInfo.subresourceRange.baseMipLevel = 0;
        viewInfo.subresourceRange.levelCount = 1;
        viewInfo.subresourceRange.baseArrayLayer = 0;
        viewInfo.subresourceRange.layerCount = 1;

        if (vkCreateImageView(vkDeviceData->logicalDevice, &viewInfo, nullptr, &vkSwapchainData->imageViews[i]) != VK_SUCCESS) {
            for (VkImageView view : vkSwapchainData->imageViews) {
                if (view != VK_NULL_HANDLE) {
                    vkDestroyImageView(vkDeviceData->logicalDevice, view, nullptr);
                }
            }

            vkDestroySwapchainKHR(vkDeviceData->logicalDevice, vkSwapchainData->handle, nullptr);
            delete vkSwapchainData;
            delete outSwapchain;
            return SL_ERROR_IMAGE_VIEW_CREATION_FAILED;
        }
    }

    // TODO: Append legacy VkRenderPass generation here if dynamicRenderingEnabled is false.

    *pOutSwapchain = outSwapchain;
    return SL_SUCCESS;
}

SL_API void slDestroySwapchain(slSwapchain swapchain) {
    if (!swapchain) return;

    if (swapchain->pSwapchainData) {
        auto* vkSwapData = static_cast<VulkanSwapchainData*>(swapchain->pSwapchainData);
        VkDevice logicalDevice = vkSwapData->logicalDevice;

        if (logicalDevice != VK_NULL_HANDLE) {
            // Destroy the created framebuffers (if legacy route compiled them)
            for (VkFramebuffer framebuffer : vkSwapData->framebuffers) {
                if (framebuffer != VK_NULL_HANDLE) {
                    vkDestroyFramebuffer(logicalDevice, framebuffer, nullptr);
                }
            }

            // Destroy the concrete Image Views
            for (VkImageView view : vkSwapData->imageViews) {
                if (view != VK_NULL_HANDLE) {
                    vkDestroyImageView(logicalDevice, view, nullptr);
                }
            }

            // Destroy the primary Swapchain handle itself
            if (vkSwapData->handle != VK_NULL_HANDLE) {
                vkDestroySwapchainKHR(logicalDevice, vkSwapData->handle, nullptr);
            }
        }

        delete vkSwapData;
        swapchain->pSwapchainData = nullptr;
    }

    delete swapchain;
}

SL_API void slPollEvents(void) {
    if (!g_starlightInstance.initialized) {
        return;
    }

    for (const auto& instance : g_starlightInstance.instances) {
        for (const auto& window : instance->windows) {
            window->PollEvents(DispatchNativeEvent);
        }
    }
}

} // extern "C"