// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/scm_rev.h"
#include "core/emulator_settings.h"
#include "emulator.h"

namespace Core {

namespace fs = std::filesystem;

constexpr auto MAIN_LOG_FILE = "shadps5.txt";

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

    // TODO: read the title ID, title and versions from sce_sys/param.json. Until then the game
    // folder's name (usually the title ID, e.g. PPSA01234) stands in for the ID.
    const auto id = Common::FS::PathToUTF8String(game_root.filename());

    // TODO: load the game's own settings once settings can be loaded per game.

    // Move logging to the game's log file.
    if (EmulatorSettings.IsLogSeparate() && !id.empty()) {
        Common::Log::Switch(id + ".log", append_log);
    } else {
        // Keep the lines logged before the game: the main file is never truncated.
        Common::Log::Flush();
        Common::Log::Switch(MAIN_LOG_FILE, true);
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
    LOG_INFO(Loader, "Game ID: {}", id);
    LOG_INFO(Loader, "Eboot: {}", Common::FS::PathToUTF8String(eboot_name));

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
