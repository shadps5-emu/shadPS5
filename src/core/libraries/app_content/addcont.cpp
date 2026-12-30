// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-30  The game's installed additional content (DLC), for libSceAppContent and
//               libSceNpEntitlementAccess.

#include <algorithm>
#include <memory>
#include <mutex>
#include <set>
#include <system_error>
#include <utility>
#include <fmt/format.h>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/singleton.h"
#include "core/file_format/param.h"
#include "core/file_sys/fs.h"
#include "core/libraries/app_content/addcont.h"

namespace Libraries::AppContent {

// A content ID is "XX0000-PPSA01234_00-ABCDEFGHIJKLMNOP".
static constexpr size_t CONTENT_ID_SIZE = 36;
static constexpr size_t LABEL_OFFSET = 20;

static std::vector<Addcont> g_addcont;
static std::mutex g_mounted_mutex;
static std::set<std::string, std::less<>> g_mounted;

static Core::FileSys::MntPoints& Mounts() {
    return *Common::Singleton<Core::FileSys::MntPoints>::Instance();
}

static bool HasData(Core::FileSys::IBackend& files) {
    const auto root = files.OpenDir("");
    Core::FileSys::DirEntry entry;
    while (root && root->Next(entry)) {
        if (entry.name != "." && entry.name != ".." && entry.name != "sce_sys") {
            return true;
        }
    }
    return false;
}

static std::optional<Addcont> ReadAddcont(const std::filesystem::path& path) {
    const auto name = Common::FS::PathToUTF8String(path.filename());
    const auto files = Mounts().CreateBackend(path, true);
    if (!files) {
        LOG_ERROR(Lib_AppContent, "Can't open the additional content {}", name);
        return std::nullopt;
    }
    const auto json = files->ReadFile("sce_sys/param.json");
    Param param;
    if (!json || !param.Parse({reinterpret_cast<const char*>(json->data()), json->size()})) {
        LOG_ERROR(Lib_AppContent, "The additional content {} has no usable sce_sys/param.json",
                  name);
        return std::nullopt;
    }
    if (param.content_id.size() != CONTENT_ID_SIZE) {
        LOG_ERROR(Lib_AppContent, "The additional content {} has a wrong content ID: {}", name,
                  param.content_id);
        return std::nullopt;
    }
    return Addcont{param.content_id.substr(LABEL_OFFSET), path, HasData(*files)};
}

void LoadAddcont(const std::filesystem::path& folder) {
    ResetAddcont();
    std::error_code ec;
    std::vector<std::filesystem::path> paths;
    for (std::filesystem::directory_iterator it{folder, ec}, end; !ec && it != end;
         it.increment(ec)) {
        std::error_code type_ec;
        if (it->is_directory(type_ec) || Core::FileSys::IsGameArchiveFile(it->path())) {
            paths.push_back(it->path());
        }
    }
    // The same order each time, whatever the file system's is.
    std::ranges::sort(paths);
    for (const auto& path : paths) {
        auto addcont = ReadAddcont(path);
        if (!addcont) {
            continue;
        }
        if (FindAddcont(0, addcont->label)) {
            LOG_WARNING(Lib_AppContent, "The additional content {} is there twice, {} is left out",
                        addcont->label, Common::FS::PathToUTF8String(path));
            continue;
        }
        LOG_INFO(Lib_AppContent, "Additional content {}: {}{}", g_addcont.size(), addcont->label,
                 addcont->has_data ? "" : " (nothing but sce_sys)");
        g_addcont.push_back(std::move(*addcont));
    }
}

void ResetAddcont() {
    std::scoped_lock lock{g_mounted_mutex};
    for (const auto& mount_point : g_mounted) {
        Mounts().Unmount(mount_point);
    }
    g_mounted.clear();
    g_addcont.clear();
}

const std::vector<Addcont>& GetAddcont() {
    return g_addcont;
}

const Addcont* FindAddcont(u32 service_label, std::string_view label) {
    if (service_label != 0) {
        return nullptr;
    }
    const auto it = std::ranges::find(g_addcont, label, &Addcont::label);
    return it == g_addcont.end() ? nullptr : &*it;
}

std::optional<std::string> MountAddcont(const Addcont& addcont) {
    if (!addcont.has_data) {
        return std::nullopt;
    }
    std::scoped_lock lock{g_mounted_mutex};
    const auto mount_point = fmt::format("/addcont{}", &addcont - g_addcont.data());
    // Mounting what isn't there anymore would stop the emulator.
    if (!Mounts().CreateBackend(addcont.path, true)) {
        LOG_ERROR(Lib_AppContent, "Can't open {}", Common::FS::PathToUTF8String(addcont.path));
        return std::nullopt;
    }
    Mounts().Mount(addcont.path, mount_point, true);
    g_mounted.insert(mount_point);
    return mount_point;
}

bool UnmountAddcont(std::string_view mount_point) {
    std::scoped_lock lock{g_mounted_mutex};
    const auto it = g_mounted.find(mount_point);
    if (it == g_mounted.end()) {
        return false;
    }
    Mounts().Unmount(*it);
    g_mounted.erase(it);
    return true;
}

} // namespace Libraries::AppContent
