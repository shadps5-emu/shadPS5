// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-FileCopyrightText: 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-19  Copied from shadPS4 Emulator Project
//   2026-11-22  Modifications done : Only use portable user folder , adapt FindGameByID for ps5
//   2026-12-14  Games found by ID may be .pkg files too
//   2026-12-18  ShadPS4's ShaderDir, for the shader dumps.
//   2026-12-19  shadPS4's HomeDir, where the users' directories are: the PS5's /user/home.
//   2026-12-24  ShaderDumpDir, from shader_dump, and MakeShaderDumpDir: all the shader dumps go to
//               the game's folder.
//   2026-12-29  shadPS4's CustomConfigs, for the games' own settings.
//   2026-12-30  The PS5's root folder is sys_fw instead of ps5, and SetPs5Root.

#include <fstream>
#include <system_error>
#include <unordered_map>
#include "common/elf_info.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/types.h"
#include "core/file_sys/ifile.h"

#ifndef MAX_PATH
#ifdef _WIN32
// This is the maximum number of UTF-16 code units permissible in Windows file paths
#define MAX_PATH 260
#include <windows.h>
#else
// This is the maximum number of UTF-8 code units permissible in all other OSes' file paths
#define MAX_PATH 1024
#endif
#endif

namespace Common::FS {

namespace fs = std::filesystem;

void CreatePs5Folders(const fs::path& root) {
    // The PS5's folders that are there before a game or a user is. /data and /devlog are mounts
    // of /user's folders, and the games' and the users' folders are made when they are.
    static constexpr const char* folders[] = {
        "dev",
        "mnt/disc",
        "mnt/ext0",
        "mnt/sandbox",
        "mnt/usb0",
        "preinst",
        "system/common/lib",
        "system/priv/lib",
        "system/vsh/app",
        "system_ex/app",
        "system_ex/common_ex/lib",
        "system_ex/priv_ex/lib",
        "system_data/nobackup/temp",
        "system_data/priv/appmeta",
        "system_data/priv/home",
        "system_data/priv/license",
        "system_data/priv/mms",
        "system_data/savedata_prospero",
        "system_data/settings",
        "system_tmp",
        "update",
        "user/addcont",
        "user/app",
        "user/appmeta/addcont",
        "user/av_contents/photo",
        "user/av_contents/thumbnails",
        "user/av_contents/video",
        "user/data",
        "user/download",
        "user/home",
        "user/license",
        "user/patch",
        "user/system",
        "user/temp/common_temp",
        "user/temp/fsroot_temp",
        "user/trophy2/nobackup/conf",
    };
    for (const char* folder : folders) {
        std::error_code ec;
        fs::create_directories((root / folder).make_preferred(), ec);
    }
}

static auto UserPaths = [] {
    // Always use the portable user directory next to the working directory.
    const auto user_dir = std::filesystem::current_path() / PORTABLE_DIR;

    std::unordered_map<PathType, fs::path> paths;

    const auto create_path = [&](PathType shad_path, const fs::path& new_path) {
        std::error_code ec;
        std::filesystem::create_directories(new_path, ec);
        paths.insert_or_assign(shad_path, new_path);
    };

    create_path(PathType::UserDir, user_dir);
    create_path(PathType::LogDir, user_dir / LOG_DIR);
    create_path(PathType::CacheDir, user_dir / CACHE_DIR);
    create_path(PathType::ShaderDir, user_dir / SHADER_DIR);
    create_path(PathType::CustomConfigs, user_dir / CUSTOM_CONFIGS);
    CreatePs5Folders(user_dir / PS5_DIR);
    create_path(PathType::Ps5Dir, user_dir / PS5_DIR);
    create_path(PathType::HomeDir, (user_dir / PS5_DIR / HOME_DIR).make_preferred());

    return paths;
}();

bool ValidatePath(const fs::path& path) {
    if (path.empty()) {
        LOG_ERROR(Common_Filesystem, "Input path is empty, path={}", PathToUTF8String(path));
        return false;
    }

#ifdef _WIN32
    if (path.u16string().size() >= MAX_PATH) {
        LOG_ERROR(Common_Filesystem, "Input path is too long, path={}", PathToUTF8String(path));
        return false;
    }
#else
    if (path.u8string().size() >= MAX_PATH) {
        LOG_ERROR(Common_Filesystem, "Input path is too long, path={}", PathToUTF8String(path));
        return false;
    }
#endif

    return true;
}

std::string PathToUTF8String(const std::filesystem::path& path) {
    const auto u8_string = path.u8string();
    return std::string{u8_string.begin(), u8_string.end()};
}

const fs::path& GetUserPath(PathType shad_path) {
    return UserPaths.at(shad_path);
}

std::string GetUserPathString(PathType shad_path) {
    return PathToUTF8String(GetUserPath(shad_path));
}

void SetUserPath(PathType shad_path, const fs::path& new_path) {
    if (!std::filesystem::is_directory(new_path)) {
        LOG_ERROR(Common_Filesystem, "Filesystem object at new_path={} is not a directory",
                  PathToUTF8String(new_path));
        return;
    }

    UserPaths.insert_or_assign(shad_path, new_path);
}

void SetPs5Root(const fs::path& root) {
    CreatePs5Folders(root);
    SetUserPath(PathType::Ps5Dir, root);
    SetUserPath(PathType::HomeDir, (root / HOME_DIR).make_preferred());
}

fs::path GetPs5Path(std::string_view ps5_path) {
    while (ps5_path.starts_with('/')) {
        ps5_path.remove_prefix(1);
    }
    return (GetUserPath(PathType::Ps5Dir) / ps5_path).make_preferred();
}

fs::path ShaderDumpDir(std::string_view title_id) {
    const auto dumps = GetUserPath(PathType::ShaderDir) / "dumps";
    return title_id.empty() ? dumps : dumps / title_id;
}

fs::path MakeShaderDumpDir() {
    const auto& info = ElfInfo::Instance();
    auto dump_dir = ShaderDumpDir(info.IsInitialized() ? info.GameSerial() : "");
    std::error_code ec;
    fs::create_directories(dump_dir, ec);
    if (ec) {
        LOG_ERROR(Common_Filesystem, "Can't create {}: {}", PathToUTF8String(dump_dir),
                  ec.message());
    }
    return dump_dir;
}

std::optional<fs::path> FindGameByID(const fs::path& dir, const std::string& game_id,
                                     int max_depth) {
    const auto boot_path_for = [](const fs::path& root) -> std::optional<fs::path> {
        std::error_code ec;
        if (fs::is_directory(root, ec) && !ec) {
            if (!fs::exists(root / "sce_sys" / "param.json")) {
                return std::nullopt;
            }
            if (auto eboot_path = root / "eboot.bin"; fs::exists(eboot_path)) {
                return eboot_path;
            }
            return std::nullopt;
        }
        if (Core::FileSys::IsGameArchiveFile(root) &&
            Core::FileSys::ReadGameFile(root, "sce_sys/param.json").has_value()) {
            return root;
        }
        return std::nullopt;
    };

    bool is_different_game_root = false;

    // Check if this is a valid game root
    if (auto found = boot_path_for(dir)) {
        if (dir.filename() == game_id) { // Check if this is the game we're looking for
            return found;
        } else { // if not, don't waste time looking through game data folders in a different game
            is_different_game_root = true;
        }
    }

    if (is_different_game_root) {
        return std::nullopt;
    } else {
        if (auto found = boot_path_for(dir / game_id)) {
            return found;
        }
        for (const char* ext : {".zar", ".pkg", ".PKG"}) {
            if (auto found = boot_path_for(dir / (game_id + ext))) {
                return found;
            }
        }
    }

    if (max_depth <= 0) {
        return std::nullopt;
    }

    // Recursively search subdirectories
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        std::error_code entry_ec;
        if (!entry.is_directory(entry_ec) || entry_ec) {
            continue;
        }
        if (auto found = FindGameByID(entry.path(), game_id, max_depth - 1)) {
            return found;
        }
    }

    return std::nullopt;
}

} // namespace Common::FS
