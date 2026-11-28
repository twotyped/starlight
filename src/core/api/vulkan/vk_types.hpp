#pragma once
#include <vulkan/vulkan.h>
#include <vector>

// Packed into: slPhysicalDevice_t::pNativeDeviceHandle
struct VulkanPhysicalDeviceData {
    VkPhysicalDevice handle{VK_NULL_HANDLE};
    VkPhysicalDeviceProperties properties{};
    VkPhysicalDeviceFeatures features{};
};

// Packed into: slLogicalDevice_t::pDeviceData
struct VulkanLogicalDeviceData {
    VkDevice logicalDevice{VK_NULL_HANDLE};
    VkQueue graphicsQueue{VK_NULL_HANDLE};
    VkQueue presentQueue{VK_NULL_HANDLE};
    uint32_t graphicsQueueFamilyIndex{0xFFFFFFFF};
    uint32_t presentQueueFamilyIndex{0xFFFFFFFF};
};

// Packed into: slSwapchain_t::pSwapchainData
struct VulkanSwapchainData {
    VkDevice logicalDevice{VK_NULL_HANDLE}; // Owner, cached so destruction does not depend on the instance context
    VkSwapchainKHR handle{VK_NULL_HANDLE};
    VkFormat format{VK_FORMAT_UNDEFINED};
    VkColorSpaceKHR colorSpace{VK_COLOR_SPACE_SRGB_NONLINEAR_KHR};
    VkExtent2D extent{};
    VkPresentModeKHR presentMode{VK_PRESENT_MODE_FIFO_KHR};
    uint32_t imageCount{0};
    std::vector<VkImage> images;
    std::vector<VkImageView> imageViews;
    std::vector<VkFramebuffer> framebuffers; // Empty if dynamicRenderingEnabled == true
};

// Packed into: slWindowSurface_t::pSurfaceData
struct VulkanSurfaceData {
    VkInstance instance{VK_NULL_HANDLE}; // Instance the surface was created from, required for destruction
    VkSurfaceKHR handle{VK_NULL_HANDLE};
};