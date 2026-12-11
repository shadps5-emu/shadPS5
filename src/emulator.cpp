// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-07  The game's file descriptors: the standard ones at load, all closed on release.
//   2026-12-07  The video out ports and event queues, closed on release.
//   2026-12-07  With a window, SDL's events are handled on Run's thread while another waits for
//               the game, as in shadPS4; the game's end closes the window, and closing it ends
//               the emulator. Without a window, or one that can't be made, Run waits as before.
//   2026-12-08  The window's title is shadPS4's: version, branch and git description (or the
//               fork's owner), then "<id> - <title> <<app version>>".
//   2026-12-08  a .pkg, like a .zar, is a game root to boot from.
//   2026-12-09  The user at player index 1 is logged in when a game loads, and the user service
//               is terminated on release.
//   2026-12-10  The game's /download0 and /temp0 are its folders in the PS5's /user.
//   2026-12-10  A game's release clears libSceLibcInternal's heap tracing.
//   2026-12-10  Player 1's pad is made when a game loads, and libScePad's handles are let go
//               on release. Closing the window lets go of the gamepads.
//   2026-12-10  The stub calls are logged when the game ends or its window is closed, and
//               forgotten when it's released.
//   2026-12-10  The GPU stops on release, before video out.
//   2026-12-10  The presenter gets the GPU, for its rasterizer to get the draws.
//   2026-12-11  Closing the window no longer destroys the presenter while the GPU uses it: the
//               pads are let go and the emulator exits.
//   2026-12-11  APR's resolved files and AMPR's command buffers are forgotten on release.
//   2026-12-11  On release, the dialogs close, the saves are unmounted and the splash screen
//               shows again.

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <thread>
#include <vector>
#include <fmt/ranges.h>

#include "common/elf_info.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/scm_rev.h"
#include "common/singleton.h"
#include "common/thread.h"
#include "core/address_space.h"
#include "core/aerolib/stubs.h"
#include "core/emulator_settings.h"
#include "core/file_format/param.h"
#include "core/file_sys/fs.h"
#include "core/libraries/agc/agc.h"
#include "core/libraries/ampr/ampr.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/kernel/threads/thread_state.h"
#include "core/libraries/libc_internal/libc_internal.h"
#include "core/libraries/libs.h"
#include "core/libraries/pad/pad.h"
#include "core/libraries/save_data/savedata.h"
#include "core/libraries/save_data/savedatadialog.h"
#include "core/libraries/system/commondialog.h"
#include "core/libraries/system/msgdialog.h"
#include "core/libraries/system/systemservice.h"
#include "core/libraries/system/userservice.h"
#include "core/libraries/videoout/video_out.h"
#include "core/linker.h"
#include "core/loader/elf.h"
#include "core/memory.h"
#include "core/signals.h"
#include "core/user_settings.h"
#include "emulator.h"
#include "input/controller.h"
#include "sdl_window.h"
#include "video_core/renderer_vulkan/vk_presenter.h"

#ifdef _WIN32
#include "common/ntapi.h"
#endif

namespace Core {

namespace fs = std::filesystem;

Emulator::Emulator() {
    // Initialize NT API functions
#ifdef _WIN32
    Common::NtApi::Initialize();
#endif
}

Emulator::~Emulator() {
    CloseWindow();
    ReleaseGame();
}

Linker* Emulator::GetLinker() const {
    return m_loaded ? Common::Singleton<Linker>::Instance() : nullptr;
}

const Module* Emulator::GetEboot() const {
    return m_loaded ? GetLinker()->GetModule(0) : nullptr;
}

void Emulator::ReleaseGame() {
    if (m_loaded) {
        // The GPU stops, then the vblanks, and what waits on a port or a queue wakes.
        Libraries::Agc::ResetGpu();
        Libraries::VideoOut::Reset();
        Libraries::UserService::Reset();
        Libraries::Pad::Reset();
        Libraries::Ampr::Reset();
        Libraries::MsgDialog::Reset();
        Libraries::SaveData::Dialog::Reset();
        Libraries::CommonDialog::Reset();
        Libraries::SaveData::Reset();
        Libraries::SystemService::Reset();
        Libraries::Kernel::ResetEqueues();
        Libraries::Kernel::ThrState::Instance()->Reset();
        // Once no game thread is left to write to libc's heap tracing.
        Libraries::LibcInternal::Reset();
        Common::Singleton<Linker>::Instance()->Reset();
        m_loaded = false;
        Common::ElfInfo::Instance().initialized = false;
    }
    m_args.clear();
    // Calls counted before the game, too.
    Core::AeroLib::ResetStubCalls();
    // The files the last game left open, the standard ones too.
    Common::Singleton<FileSys::HandleTable>::Instance()->Reset();
}

bool Emulator::Run(fs::path file, std::vector<std::string> args,
                   std::optional<fs::path> game_folder, bool append_log) {
    if (!Load(std::move(file), std::move(args), std::move(game_folder), append_log)) {
        return false;
    }
    if constexpr (!CAN_RESERVE_GUEST_RANGES) {
        LOG_ERROR(Loader, "Games can't run in this build");
        return false;
    }
    if (m_windowed && !OpenWindow()) {
        LOG_WARNING(Frontend, "Running without a window");
    }

    auto* linker = Common::Singleton<Linker>::Instance();
    auto* main_thread = linker->Execute(m_args);
    if (!main_thread) {
        CloseWindow();
        ReleaseGame();
        return false;
    }
    int join_result = 0;
    const auto wait_for_game = [main_thread, &join_result] {
        join_result = Libraries::Kernel::posix_pthread_join(main_thread, nullptr);
        if (join_result != 0) {
            LOG_ERROR(Loader, "Can't wait for the game's first thread: {}", join_result);
        }
        auto& active = Libraries::Kernel::ThrState::Instance()->active_threads;
        for (s32 count = active.load(); count != 0; count = active.load()) {
            LOG_INFO(Loader, "The game's first thread ended; waiting for its other {} threads",
                     count);
            active.wait(count);
        }
    };
    if (!m_window) {
        wait_for_game();
    } else {
        // SDL's events on this thread, as SDL wants; the game's end closes the window.
        std::atomic<bool> game_ended{false};
        std::thread waiter{[&] {
            Common::SetCurrentThreadName("shadPS5:GameWaiter");
            wait_for_game();
            game_ended = true;
            m_window->RequestClose();
        }};
        while (m_window->IsOpen()) {
            m_window->WaitEvent();
        }
        if (!game_ended) {
            // TODO: end the game, and not the emulator, once every guest thread can be stopped.
            LOG_INFO(Frontend, "The window was closed");
            // The GPU and the game still run, so the presenter and its rasterizer stay: only the
            // pads are let go before the exit, as shadPS4 quick_exits.
            Input::Shutdown();
            Core::AeroLib::LogStubCalls();
            Common::Log::Flush();
            std::_Exit(0);
        }
        waiter.join();
        CloseWindow();
    }
    if (join_result != 0 || linker->StartupFailed()) {
        ReleaseGame();
        return false;
    }
    LOG_INFO(Loader, "The game ended");
    Core::AeroLib::LogStubCalls();
    return true;
}

std::string Emulator::WindowTitle(std::string_view id, std::string_view title,
                                  std::string_view app_version) {
    const std::string game = fmt::format("{} - {} <{}>", id, title, app_version);
    const std::string remote_url(Common::g_scm_remote_url);
    const std::string remote_host = Common::GetRemoteNameFromLink();
    // Builds of shadps5-emu's own repository don't name it; a fork's name its owner.
    const bool upstream = remote_host == "shadps5-emu" || remote_url.empty();
    if (Common::g_is_release) {
        return upstream ? fmt::format("shadPS5 v{} | {}", Common::g_version, game)
                        : fmt::format("shadPS5 {}/v{} | {}", remote_host, Common::g_version, game);
    }
    return upstream ? fmt::format("shadPS5 v{} {} {} | {}", Common::g_version, Common::g_scm_branch,
                                  Common::g_scm_desc, game)
                    : fmt::format("shadPS5 v{} {}/{} {} | {}", Common::g_version, remote_host,
                                  Common::g_scm_branch, Common::g_scm_desc, game);
}

bool Emulator::OpenWindow() {
    // The same names as Load logs.
    const std::string title = m_param.title.empty() ? "Unknown title" : m_param.title;
    const std::string app_version = m_param.app_ver.empty() ? "Unknown version" : m_param.app_ver;
    m_window = Frontend::WindowSDL::Create(EmulatorSettings.GetWindowWidth(),
                                           EmulatorSettings.GetWindowHeight(),
                                           WindowTitle(m_param.GameId(), title, app_version));
    if (!m_window) {
        return false;
    }
    m_presenter = Vulkan::Presenter::Create(*m_window, &Libraries::Agc::Gpu());
    if (!m_presenter) {
        m_window.reset();
        return false;
    }
    return true;
}

void Emulator::CloseWindow() {
    // The gamepads' light bars go out, and SDL lets go of them before its gamepads stop.
    Input::Shutdown();
    m_presenter.reset();
    m_window.reset();
}

namespace {

struct SdkVersions {
    u32 ps5 = 0;
    u32 ps4 = 0;
};

SdkVersions ReadCompiledSdkVersions(Loader::Elf& elf) {
    const auto elf_pheader = elf.GetProgramHeader();
    auto i_procparam = std::find_if(elf_pheader.begin(), elf_pheader.end(), [](const auto& entry) {
        return entry.p_type == PT_SCE_PROCPARAM;
    });
    constexpr u64 used_size = 0x18;
    if (i_procparam == elf_pheader.end() || i_procparam->p_filesz < used_size) {
        return {};
    }
    std::array<u8, used_size> param{};
    if (!elf.TryLoadSegment(reinterpret_cast<u64>(param.data()), i_procparam->p_offset,
                            used_size)) {
        return {};
    }
    u64 size = 0;
    std::memcpy(&size, param.data(), sizeof(size));
    if (size < used_size) {
        return {};
    }
    SdkVersions versions;
    std::memcpy(&versions.ps4, param.data() + 0x10, sizeof(u32));
    std::memcpy(&versions.ps5, param.data() + 0x14, sizeof(u32));
    return versions;
}

} // namespace

bool Emulator::Load(fs::path file, std::vector<std::string> args,
                    std::optional<fs::path> p_game_folder, bool append_log) {
    Common::SetCurrentThreadName("shadPS5:Main");
    // Nothing about the previous game stays valid if this one fails.
    Common::ElfInfo::Instance().initialized = false;
    ReleaseGame();

    if (fs::is_directory(file)) {
        file /= "eboot.bin";
    }

    fs::path game_folder;

    // Archive detection.
    fs::path archive_path;
    fs::path archive_inner;
    {
        fs::path accum;
        bool found = false;
        for (const auto& comp : file) {
            if (!found) {
                accum /= comp;
                if (FileSys::HasGameArchiveExtension(comp)) {
                    found = true;
                    archive_path = accum;
                }
            } else {
                archive_inner /= comp;
            }
        }
        // Only treat it as an archive if the .zar or .pkg element is a real file.
        if (found && !fs::is_regular_file(archive_path)) {
            found = false;
            archive_path.clear();
        }
        if (found && archive_inner.empty()) {
            archive_inner = "eboot.bin";
        }
    }
    const bool from_archive = !archive_path.empty();

    fs::path eboot_name;

    if (from_archive) {
        game_folder = archive_path;
        file = archive_path / archive_inner;
        eboot_name = archive_inner;
    }

    const auto resolve_relative_path = [](const fs::path& path, const fs::path& base) {
        // WinFSP-backed mounts can reject canonical path queries while normal reads still work.
        std::error_code relative_error;
        auto relative_path = fs::relative(path, base, relative_error);
        if (relative_error) {
            LOG_WARNING(Common_Filesystem,
                        "Failed to canonicalize executable path {} relative to {}: {}. Falling "
                        "back to lexical path resolution.",
                        Common::FS::PathToUTF8String(path), Common::FS::PathToUTF8String(base),
                        relative_error.message());

            relative_path = path.lexically_relative(base);
        }
        return relative_path;
    };

    if (!from_archive) {
        if (p_game_folder.has_value()) {
            game_folder = p_game_folder.value();
            eboot_name = resolve_relative_path(file, game_folder);
        } else {
            game_folder = file.parent_path();
            eboot_name = resolve_relative_path(file, game_folder);
        }
    }

    if (eboot_name.empty() || *eboot_name.begin() == "..") {
        LOG_CRITICAL(Loader, "{} is not inside the game folder {}",
                     Common::FS::PathToUTF8String(file), Common::FS::PathToUTF8String(game_folder));
        return false;
    }

    if (!FileSys::OpenGameBackend(game_folder)) {
        LOG_CRITICAL(Loader, "Can't open the game at {}",
                     Common::FS::PathToUTF8String(game_folder));
        return false;
    }

    // Applications expect to be run from /app0 so mount the file's parent path as app0.
    auto* mnt = Common::Singleton<FileSys::MntPoints>::Instance();
    mnt->Mount(game_folder, "/app0", true);
    // The game's stdin, stdout and stderr: descriptors 0 to 2.
    Common::Singleton<FileSys::HandleTable>::Instance()->CreateStdHandles();

    // Load param.json details if it exists.
    m_param.Reset();
    bool param_json_exists = false;
    if (const auto data = mnt->ReadFile("/app0/sce_sys/param.json")) {
        if (m_param.Parse({reinterpret_cast<const char*>(data->data()), data->size()})) {
            param_json_exists = true;
        } else {
            LOG_ERROR(Loader, "Could not read sce_sys/param.json in {}",
                      Common::FS::PathToUTF8String(game_folder));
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

    LOG_INFO(Loader, "Game folder: {}", Common::FS::PathToUTF8String(game_folder));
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

    // The game's own folders in the PS5's /user, mounted where the game looks for them.
    if (!id.empty()) {
        const auto download_dir = Common::FS::GetPs5Path(Common::FS::DOWNLOAD_DIR) / id;
        const auto temp_dir = Common::FS::GetPs5Path(Common::FS::APP_TEMP_DIR) / (id + "_000");
        std::error_code ec;
        for (const auto& dir :
             {download_dir, temp_dir, Common::FS::GetPs5Path(Common::FS::APPMETA_DIR) / id}) {
            std::filesystem::create_directories(dir, ec);
        }
        mnt->Mount(download_dir, "/download0");
        mnt->Mount(temp_dir, "/temp0");
    }

    const auto guest_eboot_path = "/app0/" + eboot_name.generic_string();
    // shadPS4 asserts here; shadPS5 reports it and returns.
    if (!mnt->Exists(guest_eboot_path)) {
        LOG_CRITICAL(Loader, "Guest app's main executable {} does not exist", guest_eboot_path);
        return false;
    }

    // The eboot must be a decrypted PS5 executable. shadPS4 only reads its SDK version here.
    Loader::Elf elf;
    elf.Open(mnt->Open(guest_eboot_path));
    if (!elf.IsElfFile()) {
        LOG_CRITICAL(Loader, "{} is not a PS5 executable (ELF or SELF)", guest_eboot_path);
        return false;
    }
    if (elf.IsEncrypted()) {
        LOG_CRITICAL(Loader, "{} is encrypted, shadPS5 needs a decrypted dump", guest_eboot_path);
        return false;
    }
    if (!elf.IsNextGen()) {
        LOG_CRITICAL(Loader, "{} is a PS4 executable, PS4 games run on shadPS4", guest_eboot_path);
        return false;
    }
    if (elf.IsSharedLib()) {
        LOG_CRITICAL(Loader, "{} is a library, not an executable", guest_eboot_path);
        return false;
    }
    LOG_DEBUG(Loader, "{}", elf.ElfHeaderStr());
    const SdkVersions eboot_sdk = ReadCompiledSdkVersions(elf);
    LOG_INFO(Loader, "eboot SDK version: {:#x} ({}), PS4 SDK version: {:#x} ({})", eboot_sdk.ps5,
             Param::FormatBcdVersion(eboot_sdk.ps5), eboot_sdk.ps4,
             Param::FormatBcdVersion(eboot_sdk.ps4));

    auto& game_info = Common::ElfInfo::Instance();
    game_info.game_serial = id;
    game_info.title = title;
    game_info.app_ver = app_version;
    game_info.firmware_ver = fw_version & 0xFFF00000;
    game_info.raw_firmware_ver = fw_version;
    game_info.sdk_ver = eboot_sdk.ps5;
    game_info.ps4_sdk_ver = eboot_sdk.ps4;
    game_info.attribute = m_param.attribute;
    game_info.attribute3 = m_param.attribute3;
    game_info.game_folder = game_folder;
    game_info.initialized = true;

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

    // The game's memory: param.json decides how much of it is flexible memory.
    const u64 memory_size = GuestMemorySize(m_param.memory);
    if (memory_size == 0) {
        LOG_CRITICAL(Kernel_Vmm,
                     "param.json asks for more flexible memory and page tables than a PS5 game "
                     "has ({} MiB)",
                     (GUEST_MEMORY_BUDGET - RESERVED_CACHE_SIZE) / 1_MB);
        return false;
    }
    const u64 flexible_size = FlexibleMemorySize(m_param.memory);
    LOG_INFO(Kernel_Vmm, "Flexible memory: {} MiB, direct memory: {} MiB", flexible_size / 1_MB,
             (memory_size - flexible_size) / 1_MB);

    if constexpr (CAN_RESERVE_GUEST_RANGES) {
        // The address space is reserved the first time, and stays for the rest of the run.
        MemoryManager* memory = nullptr;
        try {
            memory = Memory::Instance();
        } catch (const std::exception& e) {
            LOG_CRITICAL(Kernel_Vmm, "Can't set up the guest's address space: {}", e.what());
            return false;
        }
        if (!memory->SetupMemoryRegions(m_param.memory)) {
            LOG_CRITICAL(Kernel_Vmm, "Can't set up the game's memory");
            return false;
        }

        // Faults in the game's code are reported, and the CPU patches can handle some.
        Signals::Instance();
        auto* linker = Common::Singleton<Linker>::Instance();
        // Whatever this game loads is let go if it can't start.
        m_loaded = true;
        const auto fail = [this] {
            ReleaseGame();
            return false;
        };
        // The first user is logged in, as on a console with one controller.
        UserManagement.LoginUser(UserManagement.GetUserByPlayerIndex(1), 1);
        // Their pad: the keyboard, and the window's gamepads.
        Input::Initialize();
        Libraries::InitHLELibs(&linker->GetHLESymbols());
        if (linker->LoadModule(guest_eboot_path) != 0) {
            LOG_CRITICAL(Loader, "Can't load {}", guest_eboot_path);
            return fail();
        }
        const Module* eboot = linker->GetModule(0);
        LOG_INFO(Loader, "Loaded {} at {:#x}, entry point {:#x}", guest_eboot_path,
                 eboot->GetBaseAddress(), eboot->GetEntryAddress());
        std::vector<std::string_view> needed;
        for (const auto& module : eboot->GetImportModules()) {
            needed.push_back(module.name);
        }
        LOG_INFO(Loader, "It needs {} modules: {}", needed.size(), fmt::join(needed, ", "));
        LOG_INFO(Loader, "It imports {} symbols and exports {}", eboot->import_sym.GetSize(),
                 eboot->export_sym.GetSize());
        if (!linker->LoadNeededModules()) {
            return fail();
        }
        if (!linker->RelocateAllImports()) {
            LOG_CRITICAL(Loader, "Can't relocate the game's modules");
            return fail();
        }
    } else {
        // Games can't run in these builds anyway.
        LOG_WARNING(Kernel_Vmm, "This build's sanitizer uses the guest's address ranges, so they "
                                "are not reserved");
    }

    m_args = std::move(args);
    return true;
}

} // namespace Core
