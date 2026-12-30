// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  The input settings are loaded and saved.
//   2026-12-29  LoadGameSettings and SaveGameSettings.

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <tuple>
#include <type_traits>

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

// Calls func with the key and the setting of each one that a game can have its own value of.
template <typename Group, typename Func>
void ForEachGameSetting(Group& group, Func&& func) {
    std::apply([&](const auto&... setting) { (func(setting.key, group.*setting.member), ...); },
               std::remove_const_t<Group>::GameSettings());
}

template <typename Group>
void ClearGameGroup(Group& group) {
    ForEachGameSetting(group, [](const char*, auto& setting) { setting.reset_game_specific(); });
}

// Reads the game's own values from a section of its file. A bad value is skipped, on its own: the
// global one is used.
template <typename Group>
void LoadGameGroup(Group& group, const json& root, const char* key) {
    if (!root.contains(key)) {
        return;
    }
    const auto& section = root.at(key);
    if (!section.is_object()) {
        LOG_WARNING(Config, "Ignoring {} in the game's settings: not an object", key);
        return;
    }
    ForEachGameSetting(group, [&](const char* name, auto& setting) {
        const auto it = section.find(name);
        if (it == section.end()) {
            return;
        }
        try {
            setting.set(it->template get<std::remove_cvref_t<decltype(setting.value)>>(),
                        /*game_specific=*/true);
            LOG_INFO(Config, "The game's own {}.{}: {}", key, name, it->dump());
        } catch (const std::exception& e) {
            LOG_WARNING(Config, "Ignoring {}.{} in the game's settings: {}", key, name, e.what());
        }
    });
}

// Writes the game's own values into a section of its file, and removes those it no longer has.
template <typename Group>
void SaveGameGroup(const Group& group, json& root, const char* key) {
    json section = json::object();
    if (root.contains(key) && root[key].is_object()) {
        section = root[key];
    }
    ForEachGameSetting(group, [&](const char* name, const auto& setting) {
        if (setting.game_specific_value.has_value()) {
            section[name] = *setting.game_specific_value;
        } else {
            section.erase(name);
        }
    });
    if (section.empty()) {
        root.erase(key);
    } else {
        root[key] = std::move(section);
    }
}

// The game's settings file. The title ID is the game's param.json's, so it isn't trusted to be a
// file name. Empty if it can't be one.
fs::path GameConfigPath(std::string_view title_id) {
    const auto is_allowed = [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
               c == '_' || c == '-';
    };
    if (title_id.empty() || !std::ranges::all_of(title_id, is_allowed)) {
        return {};
    }
    return Common::FS::GetUserPath(Common::FS::PathType::CustomConfigs) /
           (std::string{title_id} + ".json");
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

bool EmulatorSettingsImpl::LoadGameSettings(std::string_view title_id) {
    ClearGameSpecificOverrides();

    const auto path = GameConfigPath(title_id);
    std::error_code ec;
    if (path.empty() || !fs::exists(path, ec)) {
        return false;
    }
    try {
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

        LoadGameGroup(m_general, root, GENERAL_KEY);
        LoadGameGroup(m_log, root, LOG_KEY);
        LoadGameGroup(m_debug, root, DEBUG_KEY);
        LoadGameGroup(m_input, root, INPUT_KEY);
        LoadGameGroup(m_audio, root, AUDIO_KEY);
        LoadGameGroup(m_gpu, root, GPU_KEY);
        LoadGameGroup(m_vulkan, root, VULKAN_KEY);
        return true;
    } catch (const std::exception& e) {
        LOG_ERROR(Config, "Error loading {}: {}", Common::FS::PathToUTF8String(path), e.what());
        return false;
    }
}

bool EmulatorSettingsImpl::SaveGameSettings(std::string_view title_id) const {
    const auto path = GameConfigPath(title_id);
    if (path.empty()) {
        LOG_ERROR(Config, "Can't save the settings of a game with the title ID \"{}\"", title_id);
        return false;
    }
    try {
        json root = json::object();
        const bool exists = fs::exists(path);
        if (exists) {
            std::ifstream in{path};
            root = json::parse(in, nullptr, /*allow_exceptions=*/false);
            if (!root.is_object()) {
                LOG_WARNING(Config, "Replacing unreadable {}", Common::FS::PathToUTF8String(path));
                root = json::object();
            }
        }

        SaveGameGroup(m_general, root, GENERAL_KEY);
        SaveGameGroup(m_log, root, LOG_KEY);
        SaveGameGroup(m_debug, root, DEBUG_KEY);
        SaveGameGroup(m_input, root, INPUT_KEY);
        SaveGameGroup(m_audio, root, AUDIO_KEY);
        SaveGameGroup(m_gpu, root, GPU_KEY);
        SaveGameGroup(m_vulkan, root, VULKAN_KEY);

        if (root.empty()) {
            if (exists) {
                fs::remove(path);
            }
            return true;
        }
        fs::create_directories(path.parent_path());
        std::ofstream out{path};
        if (!out) {
            LOG_ERROR(Config, "Can't write {}", Common::FS::PathToUTF8String(path));
            return false;
        }
        out << std::setw(2) << root << '\n';
        out.flush();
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
    ClearGameGroup(m_general);
    ClearGameGroup(m_log);
    ClearGameGroup(m_debug);
    ClearGameGroup(m_input);
    ClearGameGroup(m_audio);
    ClearGameGroup(m_gpu);
    ClearGameGroup(m_vulkan);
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

fs::path EmulatorSettingsImpl::GetAddonInstallDir() const {
    const auto& dir = m_general.addon_install_dir.value;
    return dir.empty() ? Common::FS::GetUserPath(Common::FS::PathType::UserDir) / "addcont" : dir;
}

void EmulatorSettingsImpl::SetAddonInstallDir(const fs::path& dir) {
    m_general.addon_install_dir.value = dir;
}

fs::path EmulatorSettingsImpl::GetSysFwDir() const {
    const auto& dir = m_general.sys_fw_dir.value;
    const auto default_dir =
        Common::FS::GetUserPath(Common::FS::PathType::UserDir) / Common::FS::PS5_DIR;
    if (dir.empty()) {
        return default_dir;
    }
    std::error_code ec;
    if (!fs::is_directory(dir, ec)) {
        LOG_ERROR(Config, "The system firmware folder {} isn't there, using {}",
                  Common::FS::PathToUTF8String(dir), Common::FS::PathToUTF8String(default_dir));
        return default_dir;
    }
    return dir;
}

void EmulatorSettingsImpl::SetSysFwDir(const fs::path& dir) {
    m_general.sys_fw_dir.value = dir;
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
