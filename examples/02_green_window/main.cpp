#include <starlight/starlight.h>
#include <iostream>
#include <vector>

bool HandleEvent(const slEvent* event, void*) {
    if (event && event->Type == SL_EVENT_CLOSE) {
        std::cout << "Closing window..." << std::endl;
        return false; // Here we must (or, technically, should) set this to false to allow Starlight to handle the window closing.
    }

    return true;
}

int main() {
    std::cout << "Hello, Starlight!" << std::endl;

    slInitializationDesc initDesc{SL_STRUCT_TYPE_INIT_DESC};
    initDesc.GraphicsApi = SL_GRAPHICS_API_ALL;
    initDesc.DefinedFields = SL_INIT_DESC_GRAPHICS_API_BIT | SL_INIT_DESC_EVENT_CALLBACK_BIT;
    initDesc.HandleEvents = false;
    initDesc.EventCallback = HandleEvent;

    if (slInit(&initDesc) != SL_SUCCESS) {
        std::cerr << "Failed to initialize Starlight!\n";
        return -1;
    }

    slWindowInstanceDesc instanceDesc{SL_STRUCT_TYPE_WINDOW_INSTANCE_DESC};
    instanceDesc.ApplicationName = "02: Green Window";
    instanceDesc.ApplicationVersion = SL_MAKE_VERSION(1,0,0);

    instanceDesc.Width = 800;
    instanceDesc.Height = 600;
    instanceDesc.ResizableWindow = false;

    instanceDesc.graphicsApi = SL_GRAPHICS_API_VULKAN;
    instanceDesc.vk.IncludeStarlightWindowExtensions = true; // Lets Starlight enable VK_KHR_surface/VK_KHR_win32_surface for us.

    slWindowInstance instance;
    slCreateWindowInstance(&instanceDesc, &instance);

    // Get the number of physical devices
    uint32_t deviceCount = 0;
    slEnumeratePhysicalDevices(instance, &deviceCount, nullptr);

    std::vector<slPhysicalDevice> devices(deviceCount);
    if (deviceCount > 0) {
        slEnumeratePhysicalDevices(instance, &deviceCount, devices.data());
    }

    std::cout << "Found " << deviceCount << " physical device(s):\n";

    if (deviceCount > 0) {
        for (slPhysicalDevice device : devices) {
            slPhysicalDeviceProperties props;
            if (slGetPhysicalDeviceProperties(device, &props) == SL_SUCCESS) {
                std::cout << "- " << props.DeviceName << "\n";
            }
        }

        std::cout << "Selecting 0 (default)" << std::endl;
    } else {
        std::cerr << "No compatible physical devices found to select.\n";
        return -1;
    }

    slLogicalDeviceDesc deviceDesc{SL_STRUCT_TYPE_LOGICAL_DEVICE_DESC};
    deviceDesc.physicalDevice = devices[0];
    deviceDesc.EnableDynamicRendering = true;

    slLogicalDevice device;
    if (slCreateLogicalDevice(instance, &deviceDesc, &device) != SL_SUCCESS) {
        std::cerr << "Failed to create Starlight logical device layer.\n";
        return -1;
    }

    slWindowSurfaceDesc surfaceDesc{SL_STRUCT_TYPE_WINDOW_SURFACE_DESC};
    surfaceDesc.RequestedColorSpace = SL_COLOR_SPACE_SRGB_LINEAR;
    surfaceDesc.RequestedFormat = SL_SURFACE_FORMAT_BGRA8_UNORM;

    slWindow window{nullptr};
    if (slCreateWindow(instance, device, &window, &surfaceDesc) != SL_SUCCESS) {
        std::cerr << "Failed to create window!\n";
        slShutdown();
        return -1;
    }

    slSwapchainDesc swapchainDesc{SL_STRUCT_TYPE_SWAPCHAIN_DESC};
    swapchainDesc.targetWindow = window;
    swapchainDesc.BufferCount = 2;
    swapchainDesc.PresentMode = SL_PRESENT_MODE_VSYNC;

    slSwapchain swapchain{nullptr};
    if (slCreateSwapchain(device, &swapchainDesc, &swapchain) != SL_SUCCESS) {
        std::cerr << "Failed to create Starlight swapchain and bind it to target window.\n";
        slDestroyWindow(window);
        slDestroyLogicalDevice(device);
        slDestroyWindowInstance(instance);
        slShutdown();
        return -1;
    }

    std::cout << "Created swapchain for the target window." << std::endl;

    while (!slWindowShouldClose(window)) {
        slPollEvents();
    }

    slDestroySwapchain(swapchain);
    slDestroyLogicalDevice(device);
    slDestroyWindow(window);
    slDestroyWindowInstance(instance);
    slShutdown();

    return 0;
}