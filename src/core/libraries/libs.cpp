// SPDX-FileCopyrightText: Copyright 2026-2027 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's libs.cpp.
//   2026-12-13  shadPS4's HLE module registry: only libkernel is HLE so far, and no system
//               module is allowed to load as LLE in place of an HLE one yet. No guest clock or
//               per-game modules folder yet.
//   2026-12-15  libSceSysmodule is HLE. The system modules allowed to load from /system/common/lib
//               are shadPS4's, by the PS5 sysmodule table's names, from shadps5test.
//   2026-12-16  libSceVideoOut is HLE.
//   2026-12-16  libSceAgcDriver is HLE.
//   2026-12-19  libSceUserService is HLE.
//   2026-12-20  libScePad is HLE.
//   2026-12-22  libSceAudioOut is HLE.
//   2026-12-22  libSceSaveData.native is HLE.
//   2026-12-22  libSceLibcInternal is HLE, when the firmware's isn't there.
//   2026-12-24  libSceHttp loads as LLE. libSceNet and libSceNetCtl, which it calls, are HLE,
//               with no network.
//   2026-12-23  libSceNpTrophy2 and libSceNpUniversalDataSystem are HLE.
//   2026-12-23  libSceCommonDialog, libSceNpGameIntent and libSceSystemService are HLE.
//   2026-12-23  libSceSaveDataDialog.native is HLE.
//   2026-12-23  libSceMsgDialog.native is HLE.
//   2026-12-24  libSceAppContent, libSceNpEntitlementAccess and libSceNpManager are HLE.
//   2026-12-24  libSceVideodec2 is HLE.
//   2026-12-24  libSceAudiodec.native, libSceAudiodecCpu and libSceAudiodecCpuM4aac load as LLE.
//               libSceAjm.native and libSceAjmi, which the first decodes with, are HLE dummies.
//   2026-12-25  libSceAjm.native decodes.
//   2026-12-27  libSceRandom loads as LLE.
//   2026-12-27  libSceErrorDialog is HLE.
//   2026-12-30  libSceIme and libSceImeDialog are HLE.
//   2026-12-30  libSceAudioIn is HLE.
//   2026-12-29  libSceHttp2 and libSceSsl load as LLE.
//   2027-01-01  ulobjmgr, which libSceFiber registers its fibers with, loads as LLE.

#include <algorithm>
#include <array>

#include "agc/agc.h"
#include "common/logging/log.h"
#include "core/libraries/ajm/ajm.h"
#include "core/libraries/app_content/app_content.h"
#include "core/libraries/audio/audioin.h"
#include "core/libraries/audio/audioout.h"
#include "core/libraries/dialogs/common_dialog.h"
#include "core/libraries/dialogs/error_dialog.h"
#include "core/libraries/dialogs/ime.h"
#include "core/libraries/dialogs/ime_dialog.h"
#include "core/libraries/dialogs/message_dialog.h"
#include "core/libraries/dialogs/save_data_dialog.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/libc_internal/libc_internal.h"
#include "core/libraries/libs.h"
#include "core/libraries/network/net.h"
#include "core/libraries/network/netctl.h"
#include "core/libraries/np/np_entitlement_access.h"
#include "core/libraries/np/np_game_intent.h"
#include "core/libraries/np/np_manager.h"
#include "core/libraries/np/np_trophy2.h"
#include "core/libraries/np/np_universal_data_system.h"
#include "core/libraries/pad/pad.h"
#include "core/libraries/save_data/savedata.h"
#include "core/libraries/sysmodule/sysmodule.h"
#include "core/libraries/system_service/system_service.h"
#include "core/libraries/user_service/user_service.h"
#include "core/libraries/videodec/videodec2.h"
#include "core/libraries/videoout/video_out.h"

namespace Libraries {

static constexpr HleSysModule HLE_LIBRARIES[] = {
    {"libkernel.sprx", Libraries::Kernel::RegisterLib},
    {"libSceAgc.sprx", Libraries::Agc::RegisterLib},
    {"libSceAgcDriver.sprx", Libraries::Agc::RegisterDriverLib},
    {"libSceAjm.native.sprx", Libraries::Ajm::RegisterLib},
    {"libSceAjmi.sprx", Libraries::Ajm::RegisterInternalLib},
    {"libSceAppContent.sprx", Libraries::AppContent::RegisterLib},
    {"libSceAudioIn.sprx", Libraries::AudioIn::RegisterLib},
    {"libSceAudioOut.sprx", Libraries::AudioOut::RegisterLib},
    {"libSceCommonDialog.sprx", Libraries::CommonDialog::RegisterLib},
    {"libSceLibcInternal.sprx", Libraries::LibcInternal::RegisterLib},
    {"libSceErrorDialog.sprx", Libraries::ErrorDialog::RegisterLib},
    {"libSceIme.sprx", Libraries::Ime::RegisterLib},
    {"libSceImeDialog.sprx", Libraries::ImeDialog::RegisterLib},
    {"libSceMsgDialog.native.sprx", Libraries::MsgDialog::RegisterLib},
    {"libSceNet.sprx", Libraries::Net::RegisterLib},
    {"libSceNetCtl.sprx", Libraries::NetCtl::RegisterLib},
    {"libSceNpEntitlementAccess.sprx", Libraries::Np::NpEntitlementAccess::RegisterLib},
    {"libSceNpGameIntent.sprx", Libraries::Np::NpGameIntent::RegisterLib},
    {"libSceNpManager.sprx", Libraries::Np::NpManager::RegisterLib},
    {"libSceNpTrophy2.sprx", Libraries::Np::NpTrophy2::RegisterLib},
    {"libSceNpUniversalDataSystem.sprx", Libraries::Np::NpUniversalDataSystem::RegisterLib},
    {"libScePad.sprx", Libraries::Pad::RegisterLib},
    {"libSceSaveData.native.sprx", Libraries::SaveData::RegisterLib},
    {"libSceSaveDataDialog.native.sprx", Libraries::SaveDataDialog::RegisterLib},
    {"libSceSysmodule.sprx", Libraries::SysModule::RegisterLib},
    {"libSceSystemService.sprx", Libraries::SystemService::RegisterLib},
    {"libSceUserService.sprx", Libraries::UserService::RegisterLib},
    {"libSceVideodec2.sprx", Libraries::Videodec2::RegisterLib},
    {"libSceVideoOut.sprx", Libraries::VideoOut::RegisterLib}};

// System modules that load as LLE when the game ships them or the firmware has them, with the HLE
// module to use when they don't: shadPS4's list, by the PS5 sysmodule table's names, less the
// ones with no PS5 module, and libSceHttp, libSceHttp2, libSceSsl, libSceRandom and ulobjmgr. None
// has an HLE yet.
static constexpr HleSysModule ALLOWED_LLE_MODULES[] = {
    // TODO fill the list
    {"libSceNgs2.native.sprx", nullptr},
    {"libSceUlt.sprx", nullptr},
    {"libSceAvPlayer.native.sprx", nullptr},
    {"libSceAudiodec.native.sprx", nullptr},
    {"libSceAudiodecCpu.sprx", nullptr},
    {"libSceAudiodecCpuM4aac.sprx", nullptr},
    {"libSceRtc.sprx", nullptr},
    {"libSceJpegDec.sprx", nullptr},
    {"libSceJpegEnc.sprx", nullptr},
    {"libScePngDec.sprx", nullptr},
    {"libScePngEnc.sprx", nullptr},
    {"libSceJson2.sprx", nullptr},
    {"libSceCesCs.sprx", nullptr},
    {"libSceSystemGesture.sprx", nullptr},
    {"libSceXml.sprx", nullptr},
    {"libSceFiber.sprx", nullptr},
    {"libSceAmpr.sprx", nullptr},
    {"libSceHttp.sprx", nullptr},
    {"libSceHttp2.sprx", nullptr},
    {"libSceSsl.sprx", nullptr},
    {"libSceRandom.sprx", nullptr},
    {"ulobjmgr.sprx", nullptr},
};

static const HleSysModule* FindAllowedLleModule(std::string_view module_name) {
    const auto it = std::ranges::find_if(ALLOWED_LLE_MODULES, [&](const HleSysModule& module) {
        return module_name == module.module_name;
    });
    return it == std::end(ALLOWED_LLE_MODULES) ? nullptr : &*it;
}

bool IsSystemModuleLleAllowed(std::string_view module_name) {
    return FindAllowedLleModule(module_name) != nullptr;
}

const HleModuleDefinition* FindOrRegisterHleModule(HleModuleRegistry& hle_modules,
                                                   std::string_view module_name) {
    if (const auto* definition = hle_modules.FindModule(module_name)) {
        return definition;
    }
    if (const auto* lle_entry = FindAllowedLleModule(module_name);
        lle_entry && lle_entry->callback) {
        auto name = lle_entry->module_name;
        if (name.ends_with(".sprx")) {
            name.remove_suffix(5);
        }
        return &hle_modules.RegisterModule(name, lle_entry->callback);
    }
    return nullptr;
}

void InitHLELibs(HleModuleRegistry& hle_modules) {
    // TODO: the guest clock, and the per-game modules folder that turns HLE modules into LLE.
    LOG_INFO(Lib_Kernel, "Initializing HLE libraries");
    for (const auto& lib : HLE_LIBRARIES) {
        auto filename = lib.module_name;
        if (filename.ends_with(".sprx")) {
            filename.remove_suffix(5);
        }
        hle_modules.RegisterModule(filename, lib.callback);
    }
}

} // namespace Libraries
