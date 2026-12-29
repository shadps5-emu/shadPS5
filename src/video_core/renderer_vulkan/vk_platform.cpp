// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  From shadPS4's vk_platform.cpp: the debug callback and layer checks as they are.
//               SDL loads Vulkan, names the instance's extensions and makes the surface, for
//               every platform and SDL's offscreen driver. Failures return a null handle instead
//               of stopping. No layer settings, crash diagnostics, HDR or MoltenVK path yet.
//   2026-12-18  ValidationErrorCount: the errors the debug callback has had, for tests and logs to
//               check the SPIR-V the recompiler makes.
//   2026-12-29  AddressLog: what the device's addresses are of, for a lost device.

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

static VKAPI_ATTR VkBool32 VKAPI_CALL AddressBindingCallback(
    vk::DebugUtilsMessageSeverityFlagBitsEXT, vk::DebugUtilsMessageTypeFlagsEXT,
    const vk::DebugUtilsMessengerCallbackDataEXT* callback_data, void* user_data) {
    const auto* next = static_cast<const vk::BaseInStructure*>(callback_data->pNext);
    while (next != nullptr &&
           next->sType != vk::StructureType::eDeviceAddressBindingCallbackDataEXT) {
        next = next->pNext;
    }
    if (next != nullptr) {
        const bool has_object = callback_data->objectCount != 0;
        static_cast<AddressLog*>(user_data)->Add(
            *reinterpret_cast<const vk::DeviceAddressBindingCallbackDataEXT*>(next),
            has_object ? callback_data->pObjects[0].objectType : vk::ObjectType::eUnknown,
            has_object ? callback_data->pObjects[0].objectHandle : 0);
    }
    return VK_FALSE;
}

vk::UniqueDebugUtilsMessengerEXT AddressLog::CreateMessenger(vk::Instance instance) {
    if (!VULKAN_HPP_DEFAULT_DISPATCHER.vkCreateDebugUtilsMessengerEXT) {
        return {};
    }
    const vk::DebugUtilsMessengerCreateInfoEXT msg_ci = {
        .messageSeverity = vk::DebugUtilsMessageSeverityFlagBitsEXT::eInfo,
        .messageType = vk::DebugUtilsMessageTypeFlagBitsEXT::eDeviceAddressBinding,
        .pfnUserCallback = AddressBindingCallback,
        .pUserData = this,
    };
    auto [result, messenger] = instance.createDebugUtilsMessengerEXTUnique(msg_ci);
    if (result != vk::Result::eSuccess) {
        LOG_WARNING(Render_Vulkan, "Failed to log the device's addresses: {}",
                    vk::to_string(result));
        return {};
    }
    return std::move(messenger);
}

void AddressLog::Add(const vk::DeviceAddressBindingCallbackDataEXT& data, vk::ObjectType type,
                     u64 handle) {
    std::scoped_lock lock{mutex};
    ++num_events;
    if (data.bindingType == vk::DeviceAddressBindingTypeEXT::eBind) {
        ranges.emplace(data.baseAddress, Range{data.baseAddress, data.size, type, handle, 0});
        return;
    }
    const auto [first, last] = ranges.equal_range(data.baseAddress);
    const auto it = std::find_if(first, last, [&](const auto& entry) {
        return entry.second.size == data.size && entry.second.handle == handle;
    });
    if (it != last) {
        ranges.erase(it);
    }
    lost.push_back({data.baseAddress, data.size, type, handle, num_events});
    if (lost.size() > MaxLost) {
        lost.pop_front();
    }
}

std::vector<std::string> AddressLog::Describe(u64 address, u64 size) const {
    std::scoped_lock lock{mutex};
    const auto overlaps = [&](const Range& range) {
        return range.address < address + size && address < range.address + range.size;
    };
    const auto describe = [](const Range& range) {
        return fmt::format("{} {:#x}, {:#x} bytes at {:#x}", vk::to_string(range.type),
                           range.handle, range.size, range.address);
    };
    constexpr size_t MaxLines = 8;
    std::vector<std::string> lines;
    const Range* before = nullptr;
    for (const auto& [base, range] : ranges) {
        if (overlaps(range)) {
            if (lines.size() < MaxLines) {
                lines.push_back(fmt::format("{:#x} is in {}", address, describe(range)));
            }
        } else if (base < address) {
            before = &range;
        }
    }
    if (lines.empty()) {
        lines.push_back(fmt::format("{:#x} is in none of {} ranges{}", address, ranges.size(),
                                    before ? ", and after " + describe(*before) : ""));
    }
    size_t num_lost = 0;
    for (auto it = lost.rbegin(); it != lost.rend() && num_lost < MaxLines; ++it) {
        if (overlaps(*it)) {
            lines.push_back(fmt::format("{:#x} was in {}, until {} changes ago", address,
                                        describe(*it), num_events - it->lost_at));
            ++num_lost;
        }
    }
    return lines;
}

} // namespace Vulkan
