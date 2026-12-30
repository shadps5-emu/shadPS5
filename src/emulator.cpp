// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
#include <algorithm>
#include <array>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <random>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>
#include <fmt/format.h>
#include <fmt/ranges.h>

#include "common/assert.h"
#include "common/elf_info.h"
#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/scm_rev.h"
#include "common/singleton.h"
#include "common/thread.h"
#include "core/aerolib/stubs.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/exception_log.h"
#include "core/fiber_stacks.h"
#include "core/file_format/param.h"
#include "core/file_sys/fs.h"
#include "core/kernel/address_space.h"
#include "core/kernel/dynlib.h"
#include "core/kernel/exec.h"
#include "core/kernel/kernel.h"
#include "core/libraries/agc/agc.h"
#include "core/libraries/app_content/addcont.h"
#include "core/libraries/app_content/app_content.h"
#include "core/libraries/audio/audioin.h"
#include "core/libraries/audio/audioout.h"
#include "core/libraries/dialogs/common_dialog.h"
#include "core/libraries/dialogs/error_dialog.h"
#include "core/libraries/dialogs/error_dialog_ui.h"
#include "core/libraries/dialogs/ime.h"
#include "core/libraries/dialogs/ime_dialog.h"
#include "core/libraries/dialogs/ime_dialog_ui.h"
#include "core/libraries/dialogs/message_dialog.h"
#include "core/libraries/dialogs/message_dialog_ui.h"
#include "core/libraries/dialogs/save_data_dialog_ui.h"
#include "core/libraries/kernel/apr.h"
#include "core/libraries/kernel/equeue.h"
#include "core/libraries/kernel/threads/exception.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/libc_internal/libc_internal.h"
#include "core/libraries/libs.h"
#include "core/libraries/network/net.h"
#include "core/libraries/np/np_game_intent.h"
#include "core/libraries/np/np_trophy2.h"
#include "core/libraries/np/np_universal_data_system.h"
#include "core/libraries/np/trophies.h"
#include "core/libraries/np/trophy_ui.h"
#include "core/libraries/pad/pad.h"
#include "core/libraries/save_data/savedata.h"
#include "core/libraries/sysmodule/sysmodule.h"
#include "core/libraries/system_service/system_service.h"
#include "core/libraries/user_service/user_service.h"
#include "core/libraries/videoout/video_out.h"
#include "core/loader/elf.h"
#include "core/play_time.h"
#include "core/signals.h"
#include "core/thread.h"
#include "core/user_settings.h"
#include "emulator.h"
#include "input/controller.h"
#include "input/user_picker.h"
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

Proc* Emulator::GetProcess() const {
    return m_loaded ? &CurProc() : nullptr;
}

const LibraryInfo* Emulator::GetEboot() const {
    return m_loaded ? CurProc().p_dynlib.libprogram : nullptr;
}

void Emulator::ReleaseGame() {
    // The audio ports, whose output threads are the game's, before its memory goes.
    Libraries::AudioIn::Reset();
    Libraries::AudioOut::Reset();
    if (m_loaded) {
        auto& process = CurProc();
        process.p_dynlib.AbortExec();
        if (m_image.stack.stack_size != 0) {
            process.p_dynlib.p_vmspace->UnmapMemory(m_image.stack.stack_start,
                                                    m_image.stack.stack_size);
        }
        process.initial_stack_start = 0;
        process.initial_stack_size = 0;
        m_image = {};
        m_loaded = false;
    }
    // The wrappers that logged the last game's exceptions, once its imports are gone.
    Core::ExceptionLog::Reset();
    Core::FiberStacks::Reset();
    // The GPU stops first, as it flips, then the last game's video out ports and vblank thread,
    // before the queues their events are in.
    Libraries::Agc::ResetGpu();
    Libraries::VideoOut::Reset();
    Libraries::ErrorDialog::Reset();
    Libraries::Ime::Reset();
    Libraries::ImeDialog::Reset();
    Libraries::MsgDialog::Reset();
    Libraries::SaveDataDialog::Reset();
    Libraries::CommonDialog::Reset();
    Libraries::SystemService::Reset();
    Libraries::UserService::Reset();
    Libraries::Pad::Reset();
    // The event queues the last game made; their waiters wake.
    Libraries::Kernel::ResetEqueues();
    // Calls counted before the game, too.
    Core::AeroLib::ResetStubCalls();
    // The files the last game left open, the standard ones too.
    Common::Singleton<FileSys::HandleTable>::Instance()->Reset();
    // The saves it left mounted, with their files closed.
    Libraries::SaveData::Reset();
    // Its trophies, its contexts for them and for events, and the events it left.
    Libraries::Np::NpGameIntent::Reset();
    Libraries::Np::NpTrophy2::Reset();
    Libraries::Np::NpUniversalDataSystem::Reset();
    Libraries::Np::Trophies::Reset();
    // Its additional content.
    Libraries::AppContent::ResetAddcont();
    // Its network objects.
    Libraries::Net::Reset();
    // The system modules the last game loaded.
    Libraries::SysModule::Reset();
    // The kernel semaphores the last game made.
    Libraries::Kernel::ResetSemaphores();
    // Its threads that wait for a value to change.
    Libraries::Kernel::ResetSyncOnAddress();
    Libraries::Kernel::ResetExceptionHandlers();
    // And its event flags.
    Libraries::Kernel::ResetEventFlags();
    // The files it read with APR.
    Libraries::Kernel::ResetApr();
    // The tables its libc traced its heap in.
    Libraries::LibcInternal::Reset();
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

// Logs and reports why the game can't be started. Always false.
template <typename... Args>
static bool StartFailed(fmt::format_string<Args...> format, Args&&... args) {
    const std::string error = fmt::format(format, std::forward<Args>(args)...);
    LOG_CRITICAL(Loader, "{}", error);
    Common::ReportFatalError(error);
    return false;
}

bool Emulator::Run(fs::path file, std::vector<std::string> args,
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
        return StartFailed("{} is not inside the game folder {}",
                           Common::FS::PathToUTF8String(file),
                           Common::FS::PathToUTF8String(game_folder));
    }

    if (!FileSys::OpenGameBackend(game_folder)) {
        return StartFailed("Can't open the game at {}", Common::FS::PathToUTF8String(game_folder));
    }

    // Applications expect to be run from /app0 so mount the file's parent path as app0.
    auto* mnt = Common::Singleton<FileSys::MntPoints>::Instance();
    mnt->Mount(game_folder, "/app0", true);
    // The PS5's system folders, from its root folder: libSceSysmodule loads system modules from
    // /system/common/lib, /system/priv/lib and /system_ex/common_ex/lib.
    for (const std::string name : {"/system", "/system_ex"}) {
        const auto folder = Common::FS::GetPs5Path(name);
        std::error_code ec;
        if (std::filesystem::is_directory(folder, ec)) {
            mnt->Mount(folder, name, true);
        } else {
            LOG_WARNING(Loader, "Can't create {}: its modules can't be loaded",
                        Common::FS::PathToUTF8String(folder));
        }
    }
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

    // Before the log is switched, as the game can have its own log settings.
    const bool has_game_settings = EmulatorSettings.LoadGameSettings(id);
    Common::Log::ApplySettings();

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

    LOG_INFO(Config, "Game's own settings: {}{}", has_game_settings,
             has_game_settings && EmulatorSettings.GetConfigMode() != ConfigMode::Default
                 ? " (ignored, by the command line)"
                 : "");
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

    const auto guest_eboot_path = "/app0/" + eboot_name.generic_string();
    // shadPS4 asserts here; shadPS5 reports it and returns.
    if (!mnt->Exists(guest_eboot_path)) {
        return StartFailed("Guest app's main executable {} does not exist", guest_eboot_path);
    }

    // The eboot must be a decrypted PS5 executable. shadPS4 only reads its SDK version here.
    Loader::Elf elf;
    elf.Open(mnt->Open(guest_eboot_path));
    if (!elf.IsElfFile()) {
        return StartFailed("{} is not a PS5 executable (ELF or SELF)", guest_eboot_path);
    }
    if (elf.IsEncrypted()) {
        return StartFailed("{} is encrypted, shadPS5 needs a decrypted dump", guest_eboot_path);
    }
    if (!elf.IsNextGen()) {
        return StartFailed("{} is a PS4 executable, PS4 games run on shadPS4", guest_eboot_path);
    }
    if (elf.IsSharedLib()) {
        return StartFailed("{} is a library, not an executable", guest_eboot_path);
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
        return StartFailed(
            "param.json asks for more flexible memory and page tables than a PS5 game "
            "has ({} MiB)",
            (GUEST_MEMORY_BUDGET - RESERVED_CACHE_SIZE) / 1_MB);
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
            return StartFailed("Can't set up the guest's address space: {}", e.what());
        }
        if (!memory->SetupMemoryRegions(m_param.memory)) {
            return StartFailed("Can't set up the game's memory");
        }
        const bool aslr = EmulatorSettings.IsAslr();
        u32 aslr_seed = EmulatorSettings.GetAslrSeed();
        while (aslr && aslr_seed == 0) {
            aslr_seed = std::random_device{}();
        }
        memory->GetVmMap().GetAslr().SetUp(aslr, aslr_seed);
        if (aslr) {
            LOG_INFO(Kernel_Vmm, "Addresses are randomized, with aslr_seed {}", aslr_seed);
        }

        // Faults in the game's code are reported, and the CPU patches can handle some.
        Signals::Instance();
        // Only player 1 is logged in, as shadPS4 does with no controller: the others log in
        // with their controllers.
        UserManagement.LoginUser(UserManagement.GetUserByPlayerIndex(1), 1);
        // Their pad: the keyboard, and the window's gamepads, through this game's bindings.
        Input::Initialize();
        Input::LoadBindings(id);
        Libraries::Np::Trophies::Load();
        Libraries::AppContent::SetUserDefinedParams(m_param.user_defined_params);
        // One folder for each game, never the one they're all in: formatting it would empty them.
        const std::string data_name = id.empty() ? "unknown" : id;
        Libraries::AppContent::SetDataFolders(Common::FS::GetPs5Path("/user/download") / data_name,
                                              Common::FS::GetPs5Path("/user/temp") / data_name);
        if (!id.empty()) {
            Libraries::AppContent::LoadAddcont(EmulatorSettings.GetAddonInstallDir() / id);
        }
        auto& process = CurProc();
        Libraries::InitHLELibs(process.hle_modules);
        // execve: the eboot, libkernel and the stack. The game's other modules are loaded by
        // libkernel's process entry, when the game starts.
        m_loaded = true;
        // TODO: environment variables.
        const std::vector<std::string> env_vars;
        Common::Log::ErrorCapture errors;
        if (const auto error = KernExecve(process, guest_eboot_path, args, env_vars, m_image);
            error != KernelError::Ok) {
            // KernExecve lets go of what it loaded.
            m_image = {};
            m_loaded = false;
            return StartFailed(
                "{}", errors.Explain(fmt::format("Can't load {} ({})", guest_eboot_path, error)));
        }
        const LibraryInfo* eboot = process.p_dynlib.libprogram;
        LOG_INFO(Loader, "Loaded {} at {:#x}, entry point {:#x}", guest_eboot_path,
                 eboot->image_base, m_image.entry_addr);
        std::vector<std::string_view> needed;
        for (const auto& module : eboot->needed) {
            needed.push_back(module.name);
        }
        LOG_INFO(Loader, "It needs {} modules: {}", needed.size(), fmt::join(needed, ", "));
    } else {
        // Games can't run in these builds anyway.
        LOG_WARNING(Kernel_Vmm, "This build's sanitizer uses the guest's address ranges, so they "
                                "are not reserved");
    }
    return true;
}

namespace {

struct GuestProcessStart {
    Proc* proc;
    ExecveImage image;
};

#ifdef _WIN32
DWORD RunGuestProcess(void* arg) {
#else
void* RunGuestProcess(void* arg) {
#endif
    std::unique_ptr<GuestProcessStart> start{static_cast<GuestProcessStart*>(arg)};
    Proc& proc = *start->proc;
    const ExecveImage image = start->image;
    start.reset();
    auto& dl = proc.p_dynlib;
    Common::SetCurrentThreadName("Game:Main");
    DebugState.AddCurrentThreadToGuestList();

#ifndef _WIN32
    sigset_t emptyset;
    sigemptyset(&emptyset);
    pthread_sigmask(SIG_SETMASK, &emptyset, nullptr);
#endif

    if (dl.libkernel && dl.libkernel->is_hle) {
        ASSERT_MSG(dl.libkernel->hle_process_entry,
                   "The HLE libkernel has no process-entry implementation");
        dl.libkernel->hle_process_entry(image.stack.stack_base);
        UNREACHABLE_MSG("HLE libkernel process entry returned without entering the eboot");
    }

    ASSERT_MSG(image.initial_entry_addr != 0, "Exec has no initial entry address");
    RunMainEntry(image.initial_entry_addr, image.stack.stack_base);
}

} // namespace

void Emulator::Start() {
    ASSERT_MSG(m_loaded, "No game was loaded");
    // Before the game starts, so the presenter sees its first vblanks.
    if (m_windowed) {
        Common::Log::ErrorCapture errors;
        if (!OpenWindow()) {
            if (m_window_needed) {
                StartFailed("{}", errors.Explain("The game's window can't be opened"));
                Common::Log::Flush();
                std::_Exit(1);
            }
            LOG_WARNING(Frontend, "Running without a window");
        }
    }
    auto& process = CurProc();
#ifdef _WIN32
    using StartFunc = DWORD (*)(void*);
#else
    using StartFunc = void* (*)(void*);
#endif
    auto* start = new GuestProcessStart{&process, m_image};
    const VAddr stack_pointer = m_image.stack.stack_base & ~VAddr{0xf};
    ASSERT_MSG(stack_pointer > m_image.stack.stack_start,
               "Exec stack leaves no room for process startup frames");
    const NativeStack guest_stack{
        .stack_pointer = reinterpret_cast<void*>(stack_pointer),
        .stack_limit = reinterpret_cast<void*>(m_image.stack.stack_start),
        .stack_base = reinterpret_cast<void*>(m_image.stack.user_stack_top),
    };
    const int ret =
        process.main_thread.Create(static_cast<StartFunc>(RunGuestProcess), start, &guest_stack);
    if (ret != 0) {
        delete start;
    }
    ASSERT_MSG(ret == 0, "Unable to start guest process thread: {}", ret);
    PlayTime::Start(m_param.GameId());

    // The game ends the process when it exits.
    if (!m_window) {
        m_stop.wait(false);
    } else {
        // SDL's events on this thread, as SDL wants.
        while (m_window->IsOpen() && !m_stop) {
            m_window->WaitEvent();
        }
    }
    // A paused thread may hold a lock that's needed to end, as the log's.
    DebugState.ResumeGuestThreads();
    // TODO: end the game, and not the emulator, once every guest thread can be stopped.
    if (m_stop) {
        LOG_INFO(Frontend, "The launcher stopped the emulator");
    } else {
        LOG_INFO(Frontend, "The window was closed");
    }
    PlayTime::Save();
    // The controllers stop shaking, and a DualSense's triggers are let go.
    Input::Shutdown();
    // The GPU and the game still run, so the presenter and its rasterizer stay until the exit.
    Core::AeroLib::LogStubCalls();
    Common::Log::Flush();
    std::_Exit(0);
}

void Emulator::RequestStop() {
    m_stop = true;
    m_stop.notify_all();
    Frontend::WindowSDL::RequestClose();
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
    // The same names as Run logs.
    const std::string title = m_param.title.empty() ? "Unknown title" : m_param.title;
    const std::string app_version = m_param.app_ver.empty() ? "Unknown version" : m_param.app_ver;
    m_window = Frontend::WindowSDL::Create(EmulatorSettings.GetWindowWidth(),
                                           EmulatorSettings.GetWindowHeight(),
                                           WindowTitle(m_param.GameId(), title, app_version));
    if (!m_window) {
        return false;
    }
    // With the GPU, whose draws its rasterizer gets.
    m_presenter = Vulkan::Presenter::Create(*m_window, &Libraries::Agc::Gpu());
    if (!m_presenter) {
        m_window.reset();
        return false;
    }
    // Over the game: who a new controller belongs to. Added once, for every window.
    static Input::UserPickerLayer user_picker;
    // And the trophies the players get.
    static Libraries::Np::Trophies::TrophyUI trophy_ui;
    // And what the game tells or asks them, also about its saves, under the other two.
    static Libraries::ErrorDialog::ErrorDialogUi error_dialog;
    static Libraries::ImeDialog::ImeDialogUi ime_dialog;
    static Libraries::MsgDialog::MsgDialogUi message_dialog;
    static Libraries::SaveDataDialog::SaveDataDialogLayer save_data_dialog;
    static const bool layers_added =
        (ImGui::Layer::AddLayer(&error_dialog), ImGui::Layer::AddLayer(&ime_dialog),
         ImGui::Layer::AddLayer(&message_dialog), ImGui::Layer::AddLayer(&save_data_dialog),
         ImGui::Layer::AddLayer(&user_picker), ImGui::Layer::AddLayer(&trophy_ui), true);
    (void)layers_added;
    Libraries::Np::Trophies::SetUnlockListener([](const auto& trophy) { trophy_ui.Show(trophy); });
    return true;
}

void Emulator::CloseWindow() {
    // The audio ports first: closing the window ends SDL's audio, which their threads play to.
    Libraries::AudioIn::Reset();
    Libraries::AudioOut::Reset();
    // The gamepads' light bars go out, and SDL lets go of them before its gamepads stop.
    Input::Shutdown();
    Libraries::Np::Trophies::SetUnlockListener(nullptr);
    m_presenter.reset();
    m_window.reset();
}

} // namespace Core
