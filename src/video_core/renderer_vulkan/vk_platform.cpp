// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  From shadPS4's vk_platform.cpp: the debug callback and layer checks as they are.
//               SDL loads Vulkan, names the instance's extensions and makes the surface, for
//               every platform and SDL's offscreen driver. Failures return a null handle instead
//               of stopping. No layer settings, crash diagnostics, HDR or MoltenVK path yet.
//   2026-12-10  ValidationErrorCount: the errors the debug callback has had, for tests and logs to
//               check the SPIR-V the recompiler makes.

#include <algorithm>
#include <atomic>
#include <cstring>
#include <vector>
#include <SDL3/SDL_vulkan.h>
#include <fmt/ranges.h>

#include "common/logging/log.h"
#include "sdl_window.h"
#include "video_core/renderer_vulkan/vk_platform.h"

namespace Vulkan {

static const char* const VALIDATION_LAYER_NAME = "VK_LAYER_KHRONOS_validation";

static std::atomic<u64> g_validation_errors{0};

u64 ValidationErrorCount() {
    return g_validation_errors.load();
}

static VKAPI_ATTR VkBool32 VKAPI_CALL DebugUtilsCallback(
    vk::DebugUtilsMessageSeverityFlagBitsEXT severity,
    [[maybe_unused]] vk::DebugUtilsMessageTypeFlagsEXT type,
    const vk::DebugUtilsMessengerCallbackDataEXT* callback_data, [[maybe_unused]] void* user_data) {

    Common::Log::Level level{};
    switch (severity) {
    case vk::DebugUtilsMessageSeverityFlagBitsEXT::eError:
        level = Common::Log::Level::Error;
        ++g_validation_errors;
        break;
    case vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning:
        level = Common::Log::Level::Info;
        break;
    case vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo:
    case vk::DebugUtilsMessageSeverityFlagBitsEXT::eVerbose:
        level = Common::Log::Level::Debug;
        break;
    default:
        level = Common::Log::Level::Info;
    }

    LOG_GENERIC(Render_Vulkan, level, "{}: {}",
                callback_data->pMessageIdName ? callback_data->pMessageIdName : "<null>",
                callback_data->pMessage ? callback_data->pMessage : "<null>");

    return VK_FALSE;
}

vk::SurfaceKHR CreateSurface(vk::Instance instance, const Frontend::WindowSDL& emu_window) {
    VkSurfaceKHR surface{};
    if (!SDL_Vulkan_CreateSurface(emu_window.GetSDLWindow(), static_cast<VkInstance>(instance),
                                  nullptr, &surface)) {
        LOG_ERROR(Render_Vulkan, "Failed to create the window's surface: {}", SDL_GetError());
        return {};
    }
    return vk::SurfaceKHR{surface};
}

static std::vector<const char*> GetInstanceExtensions(bool enable_debug_utils) {
    const auto [properties_result, properties] = vk::enumerateInstanceExtensionProperties();
    if (properties_result != vk::Result::eSuccess || properties.empty()) {
        LOG_ERROR(Render_Vulkan, "Failed to query extension properties: {}",
                  vk::to_string(properties_result));
        return {};
    }

    // The window system's extensions, as SDL names them.
    Uint32 count = 0;
    const char* const* sdl_extensions = SDL_Vulkan_GetInstanceExtensions(&count);
    if (sdl_extensions == nullptr) {
        LOG_ERROR(Render_Vulkan, "SDL has no Vulkan extensions: {}", SDL_GetError());
        return {};
    }
    std::vector<const char*> extensions{sdl_extensions, sdl_extensions + count};

    if (enable_debug_utils) {
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }

    // Sanitize extension list
    std::erase_if(extensions, [&](const char* extension) -> bool {
        const auto it =
            std::find_if(properties.begin(), properties.end(), [extension](const auto& prop) {
                return std::strcmp(extension, prop.extensionName) == 0;
            });

        if (it == properties.end()) {
            LOG_INFO(Render_Vulkan, "Candidate instance extension {} is not available", extension);
            return true;
        }
        return false;
    });

    return extensions;
}

static std::vector<const char*> GetInstanceLayers(bool enable_validation) {
    if (!enable_validation) {
        return {};
    }
    const auto [properties_result, properties] = vk::enumerateInstanceLayerProperties();
    if (properties_result != vk::Result::eSuccess || properties.empty()) {
        LOG_ERROR(Render_Vulkan, "Failed to query layer properties: {}",
                  vk::to_string(properties_result));
        return {};
    }

    std::vector<const char*> layers{VALIDATION_LAYER_NAME};

    // Sanitize layer list
    std::erase_if(layers, [&](const char* layer) -> bool {
        const auto it = std::ranges::find_if(properties, [layer](const auto& prop) {
            return std::strcmp(layer, prop.layerName) == 0;
        });
        if (it == properties.end()) {
            LOG_ERROR(Render_Vulkan, "Requested layer {} is not available", layer);
            return true;
        }
        return false;
    });

    return layers;
}

static vk::UniqueInstance CreateLoadedInstance(bool enable_validation);

vk::UniqueInstance CreateInstance(bool enable_validation) {
    LOG_INFO(Render_Vulkan, "Creating vulkan instance");

    if (!SDL_Vulkan_LoadLibrary(nullptr)) {
        LOG_ERROR(Render_Vulkan, "Failed to load Vulkan: {}", SDL_GetError());
        return {};
    }
    auto instance = CreateLoadedInstance(enable_validation);
    if (!instance) {
        SDL_Vulkan_UnloadLibrary();
    }
    return instance;
}

// With Vulkan loaded.
static vk::UniqueInstance CreateLoadedInstance(bool enable_validation) {
    const auto get_instance_proc_addr =
        reinterpret_cast<PFN_vkGetInstanceProcAddr>(SDL_Vulkan_GetVkGetInstanceProcAddr());
    if (get_instance_proc_addr == nullptr) {
        LOG_ERROR(Render_Vulkan, "Vulkan has no vkGetInstanceProcAddr: {}", SDL_GetError());
        return {};
    }
    VULKAN_HPP_DEFAULT_DISPATCHER.init(get_instance_proc_addr);

    const auto [available_version_result, available_version] =
        VULKAN_HPP_DEFAULT_DISPATCHER.vkEnumerateInstanceVersion
            ? vk::enumerateInstanceVersion()
            : vk::ResultValue(vk::Result::eSuccess, VK_API_VERSION_1_0);
    if (available_version_result != vk::Result::eSuccess) {
        LOG_ERROR(Render_Vulkan, "Failed to query Vulkan API version: {}",
                  vk::to_string(available_version_result));
        return {};
    }
    if (available_version < TargetVulkanApiVersion) {
        LOG_ERROR(
            Render_Vulkan, "Vulkan {}.{} is required, but only {}.{} is supported by instance!",
            VK_VERSION_MAJOR(TargetVulkanApiVersion), VK_VERSION_MINOR(TargetVulkanApiVersion),
            VK_VERSION_MAJOR(available_version), VK_VERSION_MINOR(available_version));
        return {};
    }

    const auto layers = GetInstanceLayers(enable_validation);
    const auto extensions = GetInstanceExtensions(true);
    if (extensions.empty()) {
        return {};
    }

    const vk::ApplicationInfo application_info = {
        .pApplicationName = "shadPS5",
        .applicationVersion = VK_MAKE_VERSION(1, 0, 0),
        .pEngineName = "shadPS5 Vulkan",
        .engineVersion = VK_MAKE_VERSION(1, 0, 0),
        .apiVersion = available_version,
    };

    const std::string extensions_string = fmt::format("{}", fmt::join(extensions, ", "));
    const std::string layers_string = fmt::format("{}", fmt::join(layers, ", "));
    LOG_INFO(Render_Vulkan, "Enabled instance extensions: {}", extensions_string);
    LOG_INFO(Render_Vulkan, "Enabled instance layers: {}", layers_string);

    const vk::InstanceCreateInfo instance_ci = {
        .pApplicationInfo = &application_info,
        .enabledLayerCount = static_cast<u32>(layers.size()),
        .ppEnabledLayerNames = layers.data(),
        .enabledExtensionCount = static_cast<u32>(extensions.size()),
        .ppEnabledExtensionNames = extensions.data(),
    };

    auto [instance_result, instance] = vk::createInstanceUnique(instance_ci);
    if (instance_result != vk::Result::eSuccess) {
        LOG_ERROR(Render_Vulkan, "Failed to create instance: {}", vk::to_string(instance_result));
        return {};
    }

    VULKAN_HPP_DEFAULT_DISPATCHER.init(*instance);

    return std::move(instance);
}

vk::UniqueDebugUtilsMessengerEXT CreateDebugCallback(vk::Instance instance) {
    const vk::DebugUtilsMessengerCreateInfoEXT msg_ci = {
        .messageSeverity = vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo |
                           vk::DebugUtilsMessageSeverityFlagBitsEXT::eError |
                           vk::DebugUtilsMessageSeverityFlagBitsEXT::eWarning |
                           vk::DebugUtilsMessageSeverityFlagBitsEXT::eVerbose,
        .messageType = vk::DebugUtilsMessageTypeFlagBitsEXT::eGeneral |
                       vk::DebugUtilsMessageTypeFlagBitsEXT::eValidation |
                       vk::DebugUtilsMessageTypeFlagBitsEXT::ePerformance,
        .pfnUserCallback = DebugUtilsCallback,
    };
    auto [messenger_result, messenger] = instance.createDebugUtilsMessengerEXTUnique(msg_ci);
    if (messenger_result != vk::Result::eSuccess) {
        LOG_ERROR(Render_Vulkan, "Failed to create debug callback: {}",
                  vk::to_string(messenger_result));
        return {};
    }
    return std::move(messenger);
}

} // namespace Vulkan
