// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  The input settings are loaded and saved.

#include <algorithm>
#include <fstream>
#include <iomanip>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/scm_rev.h"
#include "core/emulator_settings.h"

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace {

constexpr auto CONFIG_FILE = "config.json";
constexpr auto GENERAL_KEY = "General";
constexpr auto LOG_KEY = "Log";
constexpr auto DEBUG_KEY = "Debug";
constexpr auto INPUT_KEY = "Input";
constexpr auto AUDIO_KEY = "Audio";
constexpr auto GPU_KEY = "GPU";
constexpr auto VULKAN_KEY = "Vulkan";

fs::path ConfigPath() {
    return Common::FS::GetUserPath(Common::FS::PathType::UserDir) / CONFIG_FILE;
}

// Reads the settings in a config.json section on top of group. Keys missing from the file keep
// their current value, and a bad value leaves the whole group unchanged.
template <typename Group>
void MergeGroup(Group& group, const json& root, const char* key) {
    if (!root.contains(key)) {
        return;
    }
    const auto& section = root.at(key);
    if (!section.is_object()) {
        LOG_WARNING(Config, "Ignoring {} in {}: not an object", key, CONFIG_FILE);
        return;
    }
    json merged = group;
    merged.update(section);
    Group result = group;
    merged.get_to(result);
    group = std::move(result);
}

// Writes a group into its config.json section, keeping keys in it that shadPS5 doesn't know.
template <typename Group>
void SaveGroup(const Group& group, json& root, const char* key) {
    const json values = group;
    if (root.contains(key) && root[key].is_object()) {
        root[key].update(values);
    } else {
        root[key] = values;
    }
}

} // namespace

std::shared_ptr<EmulatorSettingsImpl> EmulatorSettingsImpl::s_instance = nullptr;
std::mutex EmulatorSettingsImpl::s_mutex;

EmulatorSettingsImpl::EmulatorSettingsImpl() = default;

EmulatorSettingsImpl::~EmulatorSettingsImpl() = default;

std::shared_ptr<EmulatorSettingsImpl> EmulatorSettingsImpl::GetInstance() {
    std::lock_guard lock{s_mutex};
    if (!s_instance) {
        s_instance = std::make_shared<EmulatorSettingsImpl>();
    }
    return s_instance;
}

void EmulatorSettingsImpl::SetInstance(std::shared_ptr<EmulatorSettingsImpl> instance) {
    std::lock_guard lock{s_mutex};
    s_instance = std::move(instance);
}

bool EmulatorSettingsImpl::Load() {
    ClearGameSpecificOverrides();

    const auto path = ConfigPath();
    try {
        std::error_code ec;
        if (!fs::exists(path, ec)) {
            LOG_INFO(Config, "No {} found, creating it with the default settings",
                     Common::FS::PathToUTF8String(path));
            SetDefaultValues();
            return Save();
        }

        std::ifstream in{path};
        if (!in) {
            LOG_ERROR(Config, "Can't open {}", Common::FS::PathToUTF8String(path));
            return false;
        }
        const json root = json::parse(in);
        if (!root.is_object()) {
            LOG_ERROR(Config, "{} is not a JSON object", Common::FS::PathToUTF8String(path));
            return false;
        }

        MergeGroup(m_general, root, GENERAL_KEY);
        MergeGroup(m_log, root, LOG_KEY);
        MergeGroup(m_debug, root, DEBUG_KEY);
        MergeGroup(m_input, root, INPUT_KEY);
        MergeGroup(m_audio, root, AUDIO_KEY);
        MergeGroup(m_gpu, root, GPU_KEY);
        MergeGroup(m_vulkan, root, VULKAN_KEY);

        // Rewrite the file after an update, so it lists any new settings.
        if (GetConfigVersion() != Common::g_scm_rev) {
            return Save();
        }
        return true;
    } catch (const std::exception& e) {
        LOG_ERROR(Config, "Error loading {}: {}", Common::FS::PathToUTF8String(path), e.what());
        return false;
    }
}

bool EmulatorSettingsImpl::Save() {
    const auto path = ConfigPath();
    try {
        // Start from the existing file so keys shadPS5 doesn't know about are kept.
        json root = json::object();
        std::error_code ec;
        if (fs::exists(path, ec)) {
            std::ifstream in{path};
            root = json::parse(in, nullptr, /*allow_exceptions=*/false);
            if (!root.is_object()) {
                LOG_WARNING(Config, "Replacing unreadable {}", Common::FS::PathToUTF8String(path));
                root = json::object();
            }
        }

        SetConfigVersion(Common::g_scm_rev);
        SaveGroup(m_general, root, GENERAL_KEY);
        SaveGroup(m_log, root, LOG_KEY);
        SaveGroup(m_debug, root, DEBUG_KEY);
        SaveGroup(m_input, root, INPUT_KEY);
        SaveGroup(m_audio, root, AUDIO_KEY);
        SaveGroup(m_gpu, root, GPU_KEY);
        SaveGroup(m_vulkan, root, VULKAN_KEY);

        fs::create_directories(path.parent_path());
        std::ofstream out{path};
        if (!out) {
            LOG_ERROR(Config, "Can't write {}", Common::FS::PathToUTF8String(path));
            return false;
        }
        out << std::setw(2) << root << '\n';
        return static_cast<bool>(out);
    } catch (const std::exception& e) {
        LOG_ERROR(Config, "Error saving {}: {}", Common::FS::PathToUTF8String(path), e.what());
        return false;
    }
}

void EmulatorSettingsImpl::SetDefaultValues() {
    m_general = GeneralSettings{};
    m_log = LogSettings{};
    m_debug = DebugSettings{};
    m_input = InputSettings{};
    m_audio = AudioSettings{};
    m_gpu = GPUSettings{};
    m_vulkan = VulkanSettings{};
}

void EmulatorSettingsImpl::ClearGameSpecificOverrides() {
    m_general.ResetGameSpecific();
    m_log.ResetGameSpecific();
    m_debug.ResetGameSpecific();
    m_input.ResetGameSpecific();
    m_audio.ResetGameSpecific();
    m_gpu.ResetGameSpecific();
    m_vulkan.ResetGameSpecific();
}

// --- Game folders ------------------------------------------------------------

bool EmulatorSettingsImpl::AddGameInstallDir(const fs::path& dir, bool enabled) {
    auto& dirs = m_general.install_dirs.value;
    if (std::ranges::any_of(dirs, [&](const GameInstallDir& d) { return d.path == dir; })) {
        return false;
    }
    dirs.push_back({dir, enabled});
    return true;
}

std::vector<fs::path> EmulatorSettingsImpl::GetGameInstallDirs() const {
    std::vector<fs::path> enabled_dirs;
    for (const auto& dir : m_general.install_dirs.value) {
        if (dir.enabled) {
            enabled_dirs.push_back(dir.path);
        }
    }
    return enabled_dirs;
}

const std::vector<GameInstallDir>& EmulatorSettingsImpl::GetAllGameInstallDirs() const {
    return m_general.install_dirs.value;
}

void EmulatorSettingsImpl::SetAllGameInstallDirs(const std::vector<GameInstallDir>& dirs) {
    m_general.install_dirs.value = dirs;
}

void EmulatorSettingsImpl::SetGameInstallDirs(const std::vector<fs::path>& dirs) {
    m_general.install_dirs.value.clear();
    for (const auto& dir : dirs) {
        AddGameInstallDir(dir, true);
    }
}

void EmulatorSettingsImpl::RemoveGameInstallDir(const fs::path& dir) {
    std::erase_if(m_general.install_dirs.value,
                  [&](const GameInstallDir& d) { return d.path == dir; });
}

void EmulatorSettingsImpl::SetGameInstallDirEnabled(const fs::path& dir, bool enabled) {
    for (auto& d : m_general.install_dirs.value) {
        if (d.path == dir) {
            d.enabled = enabled;
        }
    }
}
