// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-26  Copied from shadPS4 Emulator Project (Logging classes reduced to neccesary ones)
//   2026-12-22  shadPS4's Lib_LibcInternal, for libSceLibcInternal.
//   2026-12-24  shadPS4's Lib_Net and Lib_NetCtl.
//   2026-12-30  shadPS4's Lib_AudioIn.

#pragma once

#include <array>
#include <string_view>

namespace Common::Log {

/**
 * Specifies the sub-system that generated the log message.
 */
enum class Class {
    Log,               ///< Messages about the log system itself
    Common,            ///< Library routines
    Common_Filesystem, ///< FileSystem
    Common_Memory,     ///< Memory mapping and memory checks
    Core,              ///< LLE emulation core
    Core_Linker,       ///< The module loader
    Config,            ///< Emulator configuration (including commandline)
    Debug,             ///< Debugging tools
    Frontend,          ///< Emulator UI
    ImGui,             ///< ImGui
    Input,             ///< Input emulation
    Kernel,            ///< The HLE implementation of the PS5 kernel.
    Kernel_Event,      ///< The event management implementation of the kernel.
    Kernel_Fs,         ///< The filesystem implementation of the kernel.
    Kernel_Vmm,        ///< The virtual memory implementation of the kernel.
    Lib_Agc,           ///< The LibSceAgc implementation.
    Lib_Ajm,           ///< The LibSceAjm implementation.
    Lib_AppContent,    ///< The LibSceAppContent implementation.
    Lib_AudioIn,       ///< The LibSceAudioIn implementation.
    Lib_AudioOut,      ///< The LibSceAudioOut implementation.
    Lib_CommonDlg,     ///< The LibSceCommonDialog implementation.
    Lib_Kernel,        ///< The LibKernel implementation.
    Lib_LibcInternal,  ///< The LibSceLibcInternal implementation.
    Lib_MsgDlg,        ///< The LibSceMsgDialog implementation.
    Lib_Net,           ///< The LibSceNet implementation.
    Lib_NetCtl,        ///< The LibSceNetCtl implementation.
    Lib_NpEntitlement, ///< The LibSceNpEntitlementAccess implementation.
    Lib_NpGameIntent,  ///< The LibSceNpGameIntent implementation.
    Lib_NpManager,     ///< The LibSceNpManager implementation.
    Lib_NpTrophy2,     ///< The LibSceNpTrophy2 implementation.
    Lib_NpUds,         ///< The LibSceNpUniversalDataSystem implementation.
    Lib_Pad,           ///< The LibScePad implementation.
    Lib_SaveData,      ///< The LibSceSaveData implementation.
    Lib_SaveDataDlg,   ///< The LibSceSaveDataDialog implementation.
    Lib_SysModule,     ///< The libSceSysmodule implementation.
    Lib_SystemService, ///< The LibSceSystemService implementation.
    Lib_UserService,   ///< The LibSceUserService implementation.
    Lib_Vdec2,         ///< The LibSceVideodec2 implementation.
    Lib_VideoOut,      ///< The libSceVideoOut implementation.
    Loader,            ///< ROM loader
    Render,            ///< Video Core
    Render_Vulkan,     ///< Vulkan backend
    Render_Recompiler, ///< Shader recompiler
    Tty,               ///< Debug output from emu
    Count              ///< Total number of logging classes
};
static constexpr int NUM_LOG_CLASSES = static_cast<int>(Class::Count);

std::string_view NameOf(Class log_class);

} // namespace Common::Log
