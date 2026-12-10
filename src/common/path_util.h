// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-FileCopyrightText: 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-19  Copied from shadPS4 Emulator Project
//   2026-12-09  shadPS4's HomeDir, where the users' directories are.
//   2026-12-10  Ps5Dir, the PS5's folders under the user directory's ps5/. HomeDir is its
//               user/home.
//   2026-12-10  shadPS4's ShaderDir, for the shader dumps.

#pragma once

#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace Common::FS {

enum class PathType {
    UserDir,   // Where shadPS5 stores its data.
    LogDir,    // Where log files are stored.
    CacheDir,  // Where pipeline,shader cache,zar meta is stored.
    Ps5Dir,    // The PS5's root folder, "/".
    HomeDir,   // Where the users' directories are, the PS5's /user/home.
    ShaderDir, // Where shaders are stored.
};

constexpr auto PORTABLE_DIR = "user";

// Sub-directories contained within a user data directory
constexpr auto LOG_DIR = "log";
constexpr auto CACHE_DIR = "cache";
constexpr auto PS5_DIR = "ps5";
constexpr auto SHADER_DIR = "shader";

// Sub-directories of the PS5's root folder
constexpr auto HOME_DIR = "user/home";
constexpr auto DOWNLOAD_DIR = "user/download";
constexpr auto APPMETA_DIR = "user/appmeta";
constexpr auto APP_TEMP_DIR = "user/temp/fsroot_temp";

// Filenames
constexpr auto LOG_FILE = "shad_log.txt";

/**
 * Validates a given path.
 *
 * A given path is valid if it meets these conditions:
 * - The path is not empty
 * - The path is not too long
 *
 * @param path Filesystem path
 *
 * @returns True if the path is valid, false otherwise.
 */
[[nodiscard]] bool ValidatePath(const std::filesystem::path& path);

/**
 * Converts a filesystem path to a UTF-8 encoded std::string.
 *
 * @param path Filesystem path
 *
 * @returns UTF-8 encoded std::string.
 */
[[nodiscard]] std::string PathToUTF8String(const std::filesystem::path& path);

/**
 * Gets the filesystem path associated with the PathType enum.
 *
 * @param user_path PathType enum
 *
 * @returns The filesystem path associated with the PathType enum.
 */
[[nodiscard]] const std::filesystem::path& GetUserPath(PathType user_path);

/**
 * Gets the filesystem path associated with the PathType enum as a UTF-8 encoded std::string.
 *
 * @param user_path PathType enum
 *
 * @returns The filesystem path associated with the PathType enum as a UTF-8 encoded std::string.
 */
[[nodiscard]] std::string GetUserPathString(PathType user_path);

/**
 * Sets a new filesystem path associated with the PathType enum.
 * If the filesystem object at new_path is not a directory, this function will not do anything.
 *
 * @param user_path PathType enum
 * @param new_path New filesystem path
 */
void SetUserPath(PathType user_path, const std::filesystem::path& new_path);

/**
 * Creates the PS5's folders that are there before any game or user is: /system, /system_data,
 * /user and the others.
 *
 * @param root The PS5's root folder
 */
void CreatePs5Folders(const std::filesystem::path& root);

/**
 * Gets the host path of a PS5 path, in the PS5's root folder.
 *
 * @param ps5_path A PS5 path, such as /user/download
 *
 * @returns The host path, under the Ps5Dir path.
 */
[[nodiscard]] std::filesystem::path GetPs5Path(std::string_view ps5_path);

/**
 * Recursively searches for an installed game by its ID.
 * Limits search depth to prevent excessive filesystem traversal.
 *
 * @param dir Base directory to start the search from
 * @param game_id The game ID to search for
 * @param max_depth Maximum directory depth to search
 *
 * @returns A path to eboot.bin for an unpacked game, or the ".zar" archive itself for a
 *          packed one. std::nullopt if the game isn't found.
 */
[[nodiscard]] std::optional<std::filesystem::path> FindGameByID(const std::filesystem::path& dir,
                                                                const std::string& game_id,
                                                                int max_depth);
} // namespace Common::FS
