// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-FileCopyrightText: 2021 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-19  Copied from shadPS4 Emulator Project
//   2026-12-18  ShadPS4's ShaderDir, for the shader dumps.
//   2026-12-19  shadPS4's HomeDir, where the users' directories are: the PS5's /user/home.
//   2026-12-24  ShaderDumpDir, from shader_dump, and MakeShaderDumpDir: all the shader dumps go to
//               the game's folder.
//   2026-12-29  shadPS4's CustomConfigs, for the games' own settings.
//   2026-12-30  The PS5's root folder is sys_fw instead of ps5, and SetPs5Root.

#pragma once

#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

namespace Common::FS {

enum class PathType {
    UserDir,       // Where shadPS5 stores its data.
    LogDir,        // Where log files are stored.
    CacheDir,      // Where pipeline,shader cache,zar meta is stored.
    Ps5Dir,        // The PS5's root folder, "/".
    ShaderDir,     // Where shaders are stored.
    HomeDir,       // Where the users' directories are, the PS5's /user/home.
    CustomConfigs, // Where the games' own settings are stored.
};

constexpr auto PORTABLE_DIR = "user";

// Sub-directories contained within a user data directory
constexpr auto LOG_DIR = "log";
constexpr auto CACHE_DIR = "cache";
constexpr auto PS5_DIR = "sys_fw";
constexpr auto HOME_DIR = "user/home";
constexpr auto SHADER_DIR = "shader";
constexpr auto CUSTOM_CONFIGS = "custom_configs";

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
 * Creates the PS5's folders that are there before any game or user is: /system, /system_ex,
 * /system_data, /user and the others.
 *
 * @param root The PS5's root folder
 */
void CreatePs5Folders(const std::filesystem::path& root);

/**
 * Makes a folder the PS5's root folder, for the Ps5Dir and HomeDir paths, and creates the PS5's
 * folders in it that aren't there.
 *
 * @param root The new root folder. It has to exist.
 */
void SetPs5Root(const std::filesystem::path& root);

/**
 * Gets the host path of a PS5 path, in the PS5's root folder.
 *
 * @param ps5_path A PS5 path, such as /system/common/lib
 *
 * @returns The host path, under the Ps5Dir path.
 */
[[nodiscard]] std::filesystem::path GetPs5Path(std::string_view ps5_path);

/**
 * Gets where a game's shaders are dumped.
 *
 * @param title_id The game's title ID
 *
 * @returns user/shader/dumps/{title_id}, or the dumps folder itself when there's no title ID.
 */
[[nodiscard]] std::filesystem::path ShaderDumpDir(std::string_view title_id);

/**
 * Creates the folder the running game's shaders are dumped to, if it isn't there.
 *
 * @returns Its path: the dumps folder itself when no game is running.
 */
std::filesystem::path MakeShaderDumpDir();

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
