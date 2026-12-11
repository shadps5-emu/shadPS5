// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's libs.cpp, with no libraries yet.
//   2026-11-24  libkernel, the first library.
//   2026-12-06  libSceAgc's initialisation and register defaults.
//   2026-12-07  libSceVideoOut.
//   2026-12-09  libSceUserService.
//   2026-12-10  libSceLibcInternal's sceLibcHeapGetTraceInfo.
//   2026-12-10  libScePad.
//   2026-12-11  libSceAmpr's command buffers and libkernel's APR.
//   2026-12-11  libSceCommonDialog, libSceMsgDialog, libSceRtc, libSceSaveData,
//               libSceSaveDataDialog and libSceSystemService.

#include "common/logging/log.h"
#include "core/libraries/agc/agc.h"
#include "core/libraries/ampr/ampr.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/libc_internal/libc_internal.h"
#include "core/libraries/libs.h"
#include "core/libraries/pad/pad.h"
#include "core/libraries/rtc/rtc.h"
#include "core/libraries/save_data/savedata.h"
#include "core/libraries/save_data/savedatadialog.h"
#include "core/libraries/system/commondialog.h"
#include "core/libraries/system/msgdialog.h"
#include "core/libraries/system/systemservice.h"
#include "core/libraries/system/userservice.h"
#include "core/libraries/videoout/video_out.h"

void LinkSymbolImpl(Core::Loader::SymbolsResolver* sym, char const* nid, char const* lib,
                    u16 libversion, char const* mod, u64 symbol,
                    Core::Loader::SymbolType sym_type) {
    Core::Loader::SymbolResolver sr{};
    sr.name = nid;
    sr.library = lib;
    sr.library_version = libversion;
    sr.module = mod;
    sr.type = sym_type;
    sym->AddSymbol(sr, symbol);
}

namespace Libraries {

void InitHLELibs(Core::Loader::SymbolsResolver* sym) {
    LOG_INFO(Kernel, "Initializing HLE libraries");
    Libraries::Kernel::RegisterLib(sym);
    Libraries::Agc::RegisterLib(sym);
    Libraries::VideoOut::RegisterLib(sym);
    Libraries::UserService::RegisterLib(sym);
    Libraries::LibcInternal::RegisterLib(sym);
    Libraries::Pad::RegisterLib(sym);
    Libraries::Ampr::RegisterLib(sym);
    Libraries::CommonDialog::RegisterLib(sym);
    Libraries::MsgDialog::RegisterLib(sym);
    Libraries::Rtc::RegisterLib(sym);
    Libraries::SaveData::RegisterLib(sym);
    Libraries::SaveData::Dialog::RegisterLib(sym);
    Libraries::SystemService::RegisterLib(sym);

    // TODO: the other libraries' RegisterLib, as they're ported.
}

} // namespace Libraries
