// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's elf_info.h. The PS4's PSF attributes are param.json's attribute
//               words, and the eboot's PS4 SDK version is kept beside the PS5 one. No PS4
//               firmware constants, splash, trophies or NP communication IDs yet.

#pragma once

#include <filesystem>
#include <string>
#include <string_view>

#include "assert.h"
#include "singleton.h"
#include "types.h"

namespace Core {
class Emulator;
}

namespace Common {

class ElfInfo {
    friend class Core::Emulator;

    bool initialized = false;

    std::string game_serial{};
    std::string title{};
    std::string app_ver{};
    u32 firmware_ver = 0;
    u32 raw_firmware_ver = 0;
    // The eboot's PROCPARAM holds both: the PS5 SDK version and the PS4 one
    u32 sdk_ver = 0;
    u32 ps4_sdk_ver = 0;
    // param.json's "attribute" and "attribute3".
    u32 attribute = 0;
    u32 attribute3 = 0;

    std::filesystem::path game_folder{};

public:
    // TODO: PS5 firmware versions, when the first library behaves differently by them.

    static ElfInfo& Instance() {
        return *Singleton<ElfInfo>::Instance();
    }

    [[nodiscard]] bool IsInitialized() const {
        return initialized;
    }

    [[nodiscard]] std::string_view GameSerial() const {
        ASSERT(initialized);
        return game_serial;
    }

    [[nodiscard]] std::string_view Title() const {
        ASSERT(initialized);
        return title;
    }

    [[nodiscard]] std::string_view AppVer() const {
        ASSERT(initialized);
        return app_ver;
    }

    [[nodiscard]] u32 FirmwareVer() const {
        ASSERT(initialized);
        return firmware_ver;
    }

    [[nodiscard]] u32 RawFirmwareVer() const {
        ASSERT(initialized);
        return raw_firmware_ver;
    }

    // The PS5 SDK the eboot was built with.
    [[nodiscard]] u32 CompiledSdkVer() const {
        ASSERT(initialized);
        return sdk_ver;
    }

    [[nodiscard]] u32 CompiledPs4SdkVer() const {
        ASSERT(initialized);
        return ps4_sdk_ver;
    }

    [[nodiscard]] u32 Attribute() const {
        ASSERT(initialized);
        return attribute;
    }

    [[nodiscard]] u32 Attribute3() const {
        ASSERT(initialized);
        return attribute3;
    }

    [[nodiscard]] const std::filesystem::path& GetGameFolder() const {
        return game_folder;
    }
};

} // namespace Common
