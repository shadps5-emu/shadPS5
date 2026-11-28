// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2026 shadLauncher5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <chrono>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "common/types.h"

enum class ParamValueType {
    Null,
    Boolean,
    Integer,
    Float,
    String,
    Array,
    Object,
};

// Reads a PS5 sce_sys/param.json.
// Field documentation: https://www.psdevwiki.com/ps5/Param.json
class Param {
public:
    Param() = default;
    ~Param() = default;

    Param(const Param&) = default;
    Param(Param&&) noexcept = default;
    Param& operator=(const Param&) = default;
    Param& operator=(Param&&) noexcept = default;

    bool Open(const std::filesystem::path& filepath);

    // Parses an already-loaded param.json buffer. Resets all fields first.
    bool Parse(std::string_view json_text);

    // Clears every parsed field, including last_write and the retained source.
    void Reset();

    std::string title_id;   // "titleId",   e.g. "PPSA01234"
    std::string content_id; // "contentId", e.g. "EP9000-PPSA01234_00-..."
    std::string concept_id; // "conceptId"
    std::string title;      // titleName for `default_language`, else en-US, else the first listed
    std::string default_language; // "localizedParameters.defaultLanguage"
    std::map<s32, std::string> localized_titles;
    s64 application_category_type = -1; // -1 = key absent
    std::string category;               // human-readable applicationCategoryType
    std::string drm_type;               // "applicationDrmType"
    std::string app_ver;        // "appVersion" if present, else "contentVersion", e.g. "01.000.000"
    std::string master_version; // "masterVersion",  e.g. "01.00"
    u32 system_ver = 0;
    u32 sdk_ver = 0;
    std::string system_ver_string = "0.00";
    std::string sdk_ver_string = "0.00";

    // "attribute" and "attribute3" bit fields, 0 when absent.
    u32 attribute = 0;
    u32 attribute3 = 0;
    // "userDefinedParam1".."userDefinedParam4", for sceAppContentAppParamGetInt, 0 when absent.
    std::array<s32, 4> user_defined_params{};

    // Memory sizes the game asks for, in bytes, 0 where it sets none.
    struct MemoryParams {
        u64 flexible_size = 0;    // "kernel.flexibleMemorySize"
        u64 cpu_table_memory = 0; // "kernel.cpuPageTableSize"
        u64 gpu_table_memory = 0; // "kernel.gpuPageTableSize"
        u64 amm_table_memory = 0; // "amm.pagetableMemorySizeInMib", converted to bytes
    };
    MemoryParams memory;

    static constexpr u32 ATTRIBUTE_HDR = 0x20000000;             // attribute: HDR allowed
    static constexpr u32 ATTRIBUTE3_RESOLUTION_DETECT = 1u << 2; // attribute3: video-out info
    static constexpr u32 ATTRIBUTE3_PS5_PRO = 1u << 22;          // attribute3: PS5 Pro ("Trinity")

    [[nodiscard]] bool AllowsHdr() const {
        return (attribute & ATTRIBUTE_HDR) != 0;
    }
    // Video out reports the real resolution instead of always 4K.
    [[nodiscard]] bool DetectsResolution() const {
        return (attribute3 & ATTRIBUTE3_RESOLUTION_DETECT) != 0;
    }
    [[nodiscard]] bool SupportsPs5Pro() const {
        return (attribute3 & ATTRIBUTE3_PS5_PRO) != 0;
    }

    // The game's ID: titleId, or else the ID inside a well-formed contentId
    // ("XX0000-PPSA01234_00-..." has 36 characters). Empty if neither gives one.
    [[nodiscard]] std::string GameId() const;

    // Last-write time of the file passed to Open().
    std::chrono::system_clock::time_point last_write{};

    // titleName for language_index, falling back to the default title
    // when the game doesn't ship that language.
    [[nodiscard]] const std::string& LocalizedTitle(s32 language_index) const;

    // A param.json without a titleId is useless to the game list.
    [[nodiscard]] bool IsValid() const {
        return !title_id.empty();
    }

    struct Entry {
        // Full path to the value, e.g. "pubtools.creationDate", "disc[0].role".
        std::string key;
        // `key` with array indices collapsed.
        std::string lookup_key;
        // Scalars render as text,containers render as an item/key count.
        std::string value;
        ParamValueType type = ParamValueType::Object;
        // Nesting level, 0 for top-level keys.
        int depth = 0;
    };

    // Walks the retained source document. Empty if nothing was parsed
    // successfully. Object keys come out in sorted order.
    [[nodiscard]] std::vector<Entry> GetEntries() const;

    // The file exactly as it was read, for a raw view.
    [[nodiscard]] const std::string& RawJson() const {
        return raw_json;
    }

    // Re-indented source. Falls back to RawJson() if it doesn't parse.
    [[nodiscard]] std::string PrettyJson() const;

    [[nodiscard]] static std::string_view TypeName(ParamValueType type);
    [[nodiscard]] static std::string_view LocaleFromLanguage(s32 language_index);
    [[nodiscard]] static s32 LanguageFromLocale(std::string_view locale);
    // "applicationCategoryType" int -> label, empty for undocumented values.
    [[nodiscard]] static std::string_view CategoryName(s64 application_category_type);
    // Formats a BCD-packed version word, e.g. 0x03200000 -> "3.20".
    [[nodiscard]] static std::string FormatBcdVersion(u32 bcd);
    // Reads the top 32 bits out of a "0x0320000000000000"-style string.
    [[nodiscard]] static u32 TopU32FromHexU64String(std::string_view hex);

private:
    std::string raw_json;
};
