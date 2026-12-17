// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  From shadPS4's vk_instance.h: the instance, the physical device as shadPS4 picks
//               it, and a device with one graphics queue, the swapchain extension, and Vulkan
//               1.3's dynamic rendering and synchronization2, for presenting and ImGui. No
//               allocator, format table, feature list or profiler yet. Create fails instead of
//               stopping.

#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "common/types.h"
#include "video_core/renderer_vulkan/vk_common.h"

namespace Vulkan {

class Instance {
public:
    /// The instance and its device, or null if there's no Vulkan 1.3 device to use.
    static std::unique_ptr<Instance> Create(s32 physical_device_index, bool enable_validation);
    ~Instance();

    Instance(const Instance&) = delete;
    Instance& operator=(const Instance&) = delete;

    /// Returns a formatted string for the driver version
    std::string GetDriverVersionName();

    /// Returns the Vulkan instance
    vk::Instance GetInstance() const {
        return *instance;
    }

    /// Returns the current physical device
    vk::PhysicalDevice GetPhysicalDevice() const {
        return physical_device;
    }

    /// Returns the Vulkan device
    vk::Device GetDevice() const {
        return *device;
    }

    /// Returns the index of the selected queue family
    u32 GetGraphicsQueueFamilyIndex() const {
        return queue_family_index;
    }

    u32 GetPresentQueueFamilyIndex() const {
        return queue_family_index;
    }

    vk::Queue GetGraphicsQueue() const {
        return graphics_queue;
    }

    vk::Queue GetPresentQueue() const {
        return present_queue;
    }

    /// Returns the vendor name reported from Vulkan.
    std::string_view GetVendorName() const {
        return vendor_name;
    }

    /// Returns the device name.
    std::string_view GetModelName() const {
        return properties.deviceName;
    }

    /// Returns the API version of the device.
    u32 ApiVersion() const {
        return properties.apiVersion;
    }

private:
    Instance() = default;
    bool Init(s32 physical_device_index, bool enable_validation);

    /// Creates the logical device opportunistically enabling extensions
    bool CreateDevice();

    /// Collects telemetry information from the device.
    void CollectDeviceParameters();

    vk::UniqueInstance instance;
    vk::UniqueDebugUtilsMessengerEXT debug_callback{};
    std::vector<vk::PhysicalDevice> physical_devices;
    vk::PhysicalDevice physical_device;
    vk::UniqueDevice device;
    vk::PhysicalDeviceProperties properties;
    vk::DriverIdKHR driver_id;
    std::string vendor_name;
    std::vector<std::string> available_extensions;
    vk::Queue present_queue;
    vk::Queue graphics_queue;
    u32 queue_family_index{0};
};

} // namespace Vulkan
