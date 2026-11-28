// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <string_view>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/scm_rev.h"
#include "core/emulator_settings.h"
#include "core/file_format/param.h"
#include "core/file_sys/ifile.h"
#include "emulator.h"

namespace Core {

namespace fs = std::filesystem;

Emulator::Emulator() = default;

Emulator::~Emulator() = default;

bool Emulator::Run(fs::path file, std::vector<std::string> args,
                   std::optional<fs::path> game_folder, bool append_log) {
    if (fs::is_directory(file)) {
        file /= "eboot.bin";
    }

    // Packed games: a folder in the path is really a .zar archive file.
    {
        fs::path accum;
        for (const auto& comp : file) {
            accum /= comp;
            if (comp.extension() == ".zar" && fs::is_regular_file(accum)) {
                LOG_CRITICAL(Loader, "Packed games (.zar) are not supported yet: {}",
                             Common::FS::PathToUTF8String(accum));
                return false;
            }
        }
    }

    const auto game_root = game_folder.value_or(file.parent_path());
    const auto eboot_name = file.lexically_relative(game_root);
    if (eboot_name.empty() || *eboot_name.begin() == "..") {
        LOG_CRITICAL(Loader, "{} is not inside the game folder {}",
                     Common::FS::PathToUTF8String(file), Common::FS::PathToUTF8String(game_root));
        return false;
    }

    // Load param.json details if it exists.
    m_param.Reset();
    bool param_json_exists = false;
    if (const auto data = FileSys::ReadGameFile(game_root, "sce_sys/param.json")) {
        if (m_param.Parse({reinterpret_cast<const char*>(data->data()), data->size()})) {
            param_json_exists = true;
        } else {
            LOG_ERROR(Loader, "Could not read sce_sys/param.json in {}",
                      Common::FS::PathToUTF8String(game_root));
        }
    }

    const std::string id = m_param.GameId();
    const std::string title = m_param.title.empty() ? "Unknown title" : m_param.title;
    const std::string app_version = m_param.app_ver.empty() ? "Unknown version" : m_param.app_ver;
    const u32 fw_version = m_param.system_ver;
    // Default to the firmware version if the SDK version is not given.
    const u32 sdk_version = m_param.sdk_ver != 0 ? m_param.sdk_ver : fw_version;

    // TODO: load the game's own settings once settings can be loaded per game.

    if (EmulatorSettings.IsLogSeparate() && !id.empty()) {
        Common::Log::Switch(id + ".log", append_log);
    } else {
        Common::Log::Switch(Common::FS::LOG_FILE, append_log);
    }

    LOG_INFO(Loader, "Starting shadPS5 v{}", Common::g_version);
    LOG_INFO(Loader, "Revision {}", Common::g_scm_rev);
    LOG_INFO(Loader, "Branch {}", Common::g_scm_branch);
    LOG_INFO(Loader, "Description {}", Common::g_scm_desc);
    LOG_INFO(Loader, "Remote {} ({})", Common::g_scm_remote_name, Common::g_scm_remote_url);
    LOG_INFO(Loader, "Built {}", Common::g_scm_date);

    LOG_INFO(Config, "Log filter: {}", EmulatorSettings.GetLogFilter());
    LOG_INFO(Config, "Separate log per game: {}", EmulatorSettings.IsLogSeparate());

    LOG_INFO(Loader, "Game folder: {}", Common::FS::PathToUTF8String(game_root));
    LOG_INFO(Loader, "Eboot: {}", Common::FS::PathToUTF8String(eboot_name));

    if (param_json_exists) {
        LOG_INFO(Loader, "Game id: {} Title: {}", id, title);
        LOG_INFO(Loader, "Fw: {:#x} ({}) App Version: {}", fw_version,
                 Param::FormatBcdVersion(fw_version), app_version);
        LOG_INFO(Loader, "param.json SDK version: {:#x} ({})", sdk_version,
                 Param::FormatBcdVersion(sdk_version));
        LOG_INFO(Loader,
                 "Attributes: {:#010x} {:#010x} (HDR: {}, PS5 Pro: {}, resolution "
                 "detection: {})",
                 m_param.attribute, m_param.attribute3, m_param.AllowsHdr(),
                 m_param.SupportsPs5Pro(), m_param.DetectsResolution());

        const auto& mem = m_param.memory;
        const auto mib = [](u64 bytes) { return bytes / (1024 * 1024); };
        LOG_INFO(Loader,
                 "Memory: flexible {} MiB, CPU page table {} MiB, GPU page table {} MiB, AMM "
                 "page table {} MiB",
                 mib(mem.flexible_size), mib(mem.cpu_table_memory), mib(mem.gpu_table_memory),
                 mib(mem.amm_table_memory));
        const auto& user = m_param.user_defined_params;
        LOG_INFO(Loader, "User defined params: {} {} {} {}", user[0], user[1], user[2], user[3]);
    } else {
        LOG_WARNING(Loader, "No usable sce_sys/param.json, the game has no ID");
    }

    if (!fs::exists(file)) {
        LOG_CRITICAL(Loader, "Eboot not found: {}", Common::FS::PathToUTF8String(file));
        return false;
    }

    // The game sees its eboot as its first argument when it's given none.
    if (args.empty()) {
        args.push_back(Common::FS::PathToUTF8String(file));
    }
    constexpr std::size_t max_args = 32;
    if (args.size() > max_args) {
        LOG_ERROR(Loader, "Too many game arguments: {}, only the first {} are used", args.size(),
                  max_args);
        args.resize(max_args);
    }
    for (std::size_t i = 0; i < args.size(); ++i) {
        LOG_INFO(Loader, "Game argument {}: {}", i, args[i]);
    }

    // TODO: memory, linker, HLE libraries, window and running the game.
    LOG_WARNING(Loader, "Running games is not implemented yet");
    return true;
}

} // namespace Core
