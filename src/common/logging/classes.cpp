// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-26  Copied from shadPS4 Emulator Project (Logging classes reduced to neccesary ones)
//   2026-12-18  ImGui, for the devtools.
//   2026-12-18  shadPS4's Render_Recompiler, for the shader recompiler.
//   2026-12-18  shadPS4's Common_Memory, for the GPU's page tracking.
//   2026-12-19  shadPS4's Lib_UserService, for libSceUserService.
//   2026-12-20  shadPS4's Lib_Pad, for libScePad.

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
    case Class::Lib_Kernel:
        return "Lib.Kernel";
    case Class::Lib_Pad:
        return "Lib.Pad";
    case Class::Lib_SysModule:
        return "Lib.SysModule";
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