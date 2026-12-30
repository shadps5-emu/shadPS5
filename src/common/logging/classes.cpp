// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-26  Copied from shadPS4 Emulator Project (Logging classes reduced to neccesary ones)
//   2026-12-22  shadPS4's Lib_LibcInternal, for libSceLibcInternal.
//   2026-12-24  shadPS4's Lib_Net and Lib_NetCtl.
//   2026-12-24  shadPS4's Lib_Vdec2 and Lib_Ajm.
//   2026-12-30  shadPS4's Lib_AudioIn.

#include "common/logging/classes.h"

namespace Common::Log {

std::string_view NameOf(Class log_class) {
    switch (log_class) {
    case Class::Log:
        return "Log";
    case Class::Common:
        return "Common";
    case Class::Common_Memory:
        return "Common.Memory";
    case Class::Common_Filesystem:
        return "Common.Filesystem";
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
    case Class::Input:
        return "Input";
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
    case Class::Lib_Ajm:
        return "Lib.Ajm";
    case Class::Lib_AppContent:
        return "Lib.AppContent";
    case Class::Lib_AudioIn:
        return "Lib.AudioIn";
    case Class::Lib_AudioOut:
        return "Lib.AudioOut";
    case Class::Lib_CommonDlg:
        return "Lib.CommonDialog";
    case Class::Lib_Kernel:
        return "Lib.Kernel";
    case Class::Lib_LibcInternal:
        return "Lib.LibcInternal";
    case Class::Lib_MsgDlg:
        return "Lib.MsgDialog";
    case Class::Lib_Net:
        return "Lib.Net";
    case Class::Lib_NetCtl:
        return "Lib.NetCtl";
    case Class::Lib_NpEntitlement:
        return "Lib.NpEntitlementAccess";
    case Class::Lib_NpGameIntent:
        return "Lib.NpGameIntent";
    case Class::Lib_NpManager:
        return "Lib.NpManager";
    case Class::Lib_NpTrophy2:
        return "Lib.NpTrophy2";
    case Class::Lib_NpUds:
        return "Lib.NpUds";
    case Class::Lib_Pad:
        return "Lib.Pad";
    case Class::Lib_SaveData:
        return "Lib.SaveData";
    case Class::Lib_SaveDataDlg:
        return "Lib.SaveDataDialog";
    case Class::Lib_SysModule:
        return "Lib.SysModule";
    case Class::Lib_SystemService:
        return "Lib.SystemService";
    case Class::Lib_UserService:
        return "Lib.UserService";
    case Class::Lib_Vdec2:
        return "Lib.Vdec2";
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