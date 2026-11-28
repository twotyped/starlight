#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <vulkan/vulkan.h>

#include "core/sl_window.hpp"

namespace starlight
{

/**
 * @brief Creates a VkSurfaceKHR for a Win32 window.
 * @param instance The Vulkan instance that must have VK_KHR_surface and VK_KHR_win32_surface enabled.
 * @param nativeWindowHandle The HWND of the window, as returned by Window::GetNativeHandle().
 * @return The created surface, or VK_NULL_HANDLE on failure.
 */
VkSurfaceKHR CreateVulkanSurface(VkInstance instance, void* nativeWindowHandle);

class Win32Window : public Window {
public:
    Win32Window();
    ~Win32Window() override;

    // starlight::Window Interface
    bool Initialize(const slWindowInstanceDesc& desc, slWindowSurface surface) override;
    void PollEvents(NativeEventCallback callback) override;
    bool ShouldClose() const override { return m_shouldClose; }
    void RequestClose() override { m_shouldClose = true; }

    void* GetNativeHandle() const override { return static_cast<void*>(m_hwnd); }
    uint32_t GetWidth() const override { return m_width; }
    uint32_t GetHeight() const override { return m_height; }

    HINSTANCE GetHInstance() const { return m_hinstance; }

private:
    // Static Win32 message procedure router
    static LRESULT CALLBACK StaticWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam);
    LRESULT HandleMessage(UINT msg, WPARAM wParam, LPARAM lParam);
    void ApplyHandledMessage(UINT msg, WPARAM wParam, LPARAM lParam);

    HWND m_hwnd{NULL};
    HINSTANCE m_hinstance{NULL};
    const char* m_className{"StarlightWindowClass"};
    bool m_classRegistered{false};
};

} // namespace starlight