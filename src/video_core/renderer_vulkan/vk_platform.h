// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  From shadPS4's vk_platform.h: SDL makes the surface and names the instance's
//               extensions, for every platform and SDL's offscreen driver, and loads Vulkan.
//               Failures return a null handle instead of stopping. No layer settings or crash
//               diagnostics yet.
//   2026-12-18  shadPS4's Check helpers, which stop on a failed Vulkan call, for the post-process
//               pass.
//   2026-12-18  ValidationErrorCount.
//   2026-12-18  shadPS4's Check helpers, which stop on a failed Vulkan call, for the caches.
//   2026-12-29  AddressLog.

#pragma once

#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <fmt/format.h>

#include "common/assert.h"
#include "common/logging/log.h"
#include "common/string_literal.h"
#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Frontend {
class WindowSDL;
} // namespace Frontend

namespace Vulkan {

constexpr u32 TargetVulkanApiVersion = VK_API_VERSION_1_3;

/// The window's surface, or a null one.
vk::SurfaceKHR CreateSurface(vk::Instance instance, const Frontend::WindowSDL& emu_window);

/// An instance that can present to SDL's windows, or a null one.
vk::UniqueInstance CreateInstance(bool enable_validation);

vk::UniqueDebugUtilsMessengerEXT CreateDebugCallback(vk::Instance instance);

/// What the device's addresses are and were of, as VK_EXT_device_address_binding_report gives it.
class AddressLog {
public:
    /// The messenger that fills it in, or none. It's made after the device and gone before this.
    vk::UniqueDebugUtilsMessengerEXT CreateMessenger(vk::Instance instance);

    /// What a range of addresses is of, or what's right before it, and what it was of.
    std::vector<std::string> Describe(u64 address, u64 size) const;

    /// The callback's: a range that an object got or lost.
    void Add(const vk::DeviceAddressBindingCallbackDataEXT& data, vk::ObjectType type, u64 handle);

private:
    struct Range {
        u64 address;
        u64 size;
        vk::ObjectType type;
        u64 handle;
        // The bindings and unbindings until it was lost.
        u64 lost_at;
    };
    static constexpr size_t MaxLost = 0x10000;

    mutable std::mutex mutex;
    std::multimap<u64, Range> ranges;
    std::deque<Range> lost;
    u64 num_events{};
};

/// The errors the debug callback has had since the program started.
u64 ValidationErrorCount();

template <typename T>
concept VulkanHandleType = vk::isVulkanHandleType<T>::value;

template <VulkanHandleType HandleType>
void SetObjectName(vk::Device device, const HandleType& handle, std::string_view debug_name) {
    if (!VULKAN_HPP_DEFAULT_DISPATCHER.vkSetDebugUtilsObjectNameEXT) {
        return;
    }
    const vk::DebugUtilsObjectNameInfoEXT name_info = {
        .objectType = HandleType::objectType,
        .objectHandle = reinterpret_cast<u64>(static_cast<typename HandleType::NativeType>(handle)),
        .pObjectName = debug_name.data(),
    };
    auto result = device.setDebugUtilsObjectNameEXT(name_info);
    if (result != vk::Result::eSuccess) {
        LOG_DEBUG(Render_Vulkan, "Could not set object debug name: {}", vk::to_string(result));
    }
}

template <VulkanHandleType HandleType, typename... Args>
void SetObjectName(vk::Device device, const HandleType& handle, const char* format,
                   const Args&... args) {
    const std::string debug_name = fmt::vformat(format, fmt::make_format_args(args...));
    SetObjectName(device, handle, debug_name);
}

template <StringLiteral msg = "">
static void Check(vk::Result r) {
    if constexpr (msg.len <= 1) {
        ASSERT_MSG(r == vk::Result::eSuccess, "vk::Result={}", vk::to_string(r));
    } else {
        ASSERT_MSG(r == vk::Result::eSuccess, "Failed to {}: vk::Result={}", msg.value,
                   vk::to_string(r));
    }
}

template <StringLiteral msg = "", typename T>
static T Check(vk::ResultValue<T> r) {
    if constexpr (msg.len <= 1) {
        ASSERT_MSG(r.result == vk::Result::eSuccess, "vk::Result={}", vk::to_string(r.result));
    } else {
        ASSERT_MSG(r.result == vk::Result::eSuccess, "Failed to {}: vk::Result={}", msg.value,
                   vk::to_string(r.result));
    }
    return std::move(r.value);
}

} // namespace Vulkan
