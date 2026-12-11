// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-26  Copied from shadPS4 Emulator Project (Logging classes reduced to neccesary ones)
//   2026-12-06  Lib_Agc, for libSceAgc's functions.
//   2026-12-07  shadPS4's Kernel_Event and Lib_VideoOut, for the event queues and libSceVideoOut.
//   2026-12-07  shadPS4's Frontend, Render and Render_Vulkan, for the window and the presenter.
//   2026-12-08  shadPS4's ImGui, for the overlay.
//   2026-12-09  shadPS4's Lib_UserService, for libSceUserService.
//   2026-12-10  shadPS4's Lib_LibcInternal, for libSceLibcInternal.
//   2026-12-10  shadPS4's Lib_Pad, for libScePad.
//   2026-12-10  shadPS4's Render_Recompiler, for the shader recompiler.
//   2026-12-10  shadPS4's Common_Memory.
//   2026-12-11  shadPS4's Lib_CommonDlg, Lib_MsgDlg, Lib_Rtc, Lib_SaveData, Lib_SaveDataDialog and
//               Lib_SystemService.

#include "common/logging/classes.h"

namespace Common::Log {

std::string_view NameOf(Class log_class) {
    switch (log_class) {
    case Class::Log:
        return "Log";
    case Class::Common:
        return "Common";
    case Class::Common_Filesystem:
        return "Common.Filesystem";
    case Class::Common_Memory:
        return "Common.Memory";
    case Class::Core:
        return "Core";
    case Class::Core_Linker:
        return "Core.Linker";
    case Class::Config:
        return "Config";
    case Class::Debug:
        return "Debug";
    case Class::Frontend:
        return "Frontend";
    case Class::ImGui:
        return "ImGui";
    case Class::Kernel:
        return "Kernel";
    case Class::Kernel_Event:
        return "Kernel.Event";
    case Class::Kernel_Fs:
        return "Kernel.Fs";
    case Class::Kernel_Vmm:
        return "Kernel.Vmm";
    case Class::Lib_Agc:
        return "Lib.Agc";
    case Class::Lib_CommonDlg:
        return "Lib.CommonDlg";
    case Class::Lib_Kernel:
        return "Lib.Kernel";
    case Class::Lib_LibcInternal:
        return "Lib.LibcInternal";
    case Class::Lib_MsgDlg:
        return "Lib.MsgDlg";
    case Class::Lib_Pad:
        return "Lib.Pad";
    case Class::Lib_Rtc:
        return "Lib.Rtc";
    case Class::Lib_SaveData:
        return "Lib.SaveData";
    case Class::Lib_SaveDataDialog:
        return "Lib.SaveDataDialog";
    case Class::Lib_SystemService:
        return "Lib.SystemService";
    case Class::Lib_UserService:
        return "Lib.UserService";
    case Class::Lib_VideoOut:
        return "Lib.VideoOut";
    case Class::Loader:
        return "Loader";
    case Class::Render:
        return "Render";
    case Class::Render_Vulkan:
        return "Render.Vulkan";
    case Class::Render_Recompiler:
        return "Render.Recompiler";
    case Class::Tty:
        return "Tty";
    case Class::Count:
        return "Count";
    }
    return "Unknown";
}

} // namespace Common::Log