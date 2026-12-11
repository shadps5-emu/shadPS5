// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-26  Copied from shadPS4 Emulator Project (Logging classes reduced to neccesary ones)
//   2026-12-06  Lib_Agc, for libSceAgc's functions.
//   2026-12-07  shadPS4's Kernel_Event and Lib_VideoOut, for the event queues and libSceVideoOut.
//   2026-12-08  shadPS4's ImGui, for the overlay.
//   2026-12-09  shadPS4's Lib_UserService, for libSceUserService.
//   2026-12-10  shadPS4's Lib_LibcInternal, for libSceLibcInternal.
//   2026-12-10  shadPS4's Lib_Pad, for libScePad.
//   2026-12-10  shadPS4's Render_Recompiler, for the shader recompiler.
//   2026-12-10  shadPS4's Common_Memory, for the GPU's page tracking.
//   2026-12-11  shadPS4's Lib_CommonDlg, Lib_MsgDlg, Lib_Rtc, Lib_SaveData, Lib_SaveDataDialog and
//               Lib_SystemService, for their libraries.

#pragma once

#include <array>
#include <string_view>

namespace Common::Log {

/**
 * Specifies the sub-system that generated the log message.
 */
enum class Class {
    Log,                ///< Messages about the log system itself
    Common,             ///< Library routines
    Common_Filesystem,  ///< FileSystem
    Common_Memory,      ///< Memory mapping and memory checks
    Core,               ///< LLE emulation core
    Core_Linker,        ///< The module loader
    Config,             ///< Emulator configuration (including commandline)
    Debug,              ///< Debugging tools
    Frontend,           ///< Emulator UI
    ImGui,              ///< ImGui
    Kernel,             ///< The HLE implementation of the PS5 kernel.
    Kernel_Event,       ///< The event management implementation of the kernel.
    Kernel_Fs,          ///< The filesystem implementation of the kernel.
    Kernel_Vmm,         ///< The virtual memory implementation of the kernel.
    Lib_Agc,            ///< The LibSceAgc implementation.
    Lib_CommonDlg,      ///< The LibSceCommonDialog implementation.
    Lib_Kernel,         ///< The LibKernel implementation.
    Lib_LibcInternal,   ///< The LibSceLibcInternal implementation.
    Lib_MsgDlg,         ///< The LibSceMsgDialog implementation.
    Lib_Pad,            ///< The LibScePad implementation.
    Lib_Rtc,            ///< The LibSceRtc implementation.
    Lib_SaveData,       ///< The LibSceSaveData implementation.
    Lib_SaveDataDialog, ///< The LibSceSaveDataDialog implementation.
    Lib_SystemService,  ///< The LibSceSystemService implementation.
    Lib_UserService,    ///< The LibSceUserService implementation.
    Lib_VideoOut,       ///< The LibSceVideoOut implementation.
    Loader,             ///< ROM loader
    Render,             ///< Video Core
    Render_Vulkan,      ///< Vulkan backend
    Render_Recompiler,  ///< Shader recompiler
    Tty,                ///< Debug output from emu
    Count               ///< Total number of logging classes
};
static constexpr int NUM_LOG_CLASSES = static_cast<int>(Class::Count);

std::string_view NameOf(Class log_class);

} // namespace Common::Log
