// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright (C) 2001-2024 Free Software Foundation, Inc.
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  From shadPS4's dwarf.cpp: the EH frame header only. Reads stay inside the header,
//               and an unsupported encoding (text, function and aligned relative, indirect, or
//               unknown) fails the decoding instead of stopping the emulator.

#include <cstring>
#include <optional>
#include "common/logging/log.h"
#include "core/loader/dwarf.h"

namespace Dwarf {

template <typename T>
T get(uintptr_t addr) {
    T val;
    memcpy(&val, reinterpret_cast<void*>(addr), sizeof(T));
    return val;
}

static std::optional<uintptr_t> getEncodedP(uintptr_t& addr, uintptr_t end, u8 encoding,
                                            uintptr_t datarelBase) {
    const uintptr_t startAddr = addr;
    uintptr_t result;

    const auto read = [&]<typename T>(T) -> bool {
        if (addr > end || end - addr < sizeof(T)) {
            LOG_ERROR(Core_Linker, "EH frame header pointer at {:#x} runs past its end", addr);
            return false;
        }
        // Signed types sign extend.
        result = static_cast<uintptr_t>(get<T>(addr));
        addr += sizeof(T);
        return true;
    };

    // First get value
    bool ok = false;
    switch (encoding & DW_EH_PE_format_mask) {
    case DW_EH_PE_ptr:
        ok = read(uintptr_t{});
        break;
    case DW_EH_PE_udata2:
        ok = read(u16{});
        break;
    case DW_EH_PE_udata4:
        ok = read(u32{});
        break;
    case DW_EH_PE_udata8:
        ok = read(u64{});
        break;
    case DW_EH_PE_sdata2:
        ok = read(s16{});
        break;
    case DW_EH_PE_sdata4:
        ok = read(s32{});
        break;
    case DW_EH_PE_sdata8:
        ok = read(s64{});
        break;
    default:
        LOG_ERROR(Core_Linker, "Unsupported EH frame pointer format {:#x}", encoding);
        return std::nullopt;
    }
    if (!ok) {
        return std::nullopt;
    }

    // Then add relative offset
    switch (encoding & DW_EH_PE_application_mask) {
    case DW_EH_PE_absptr:
        // do nothing
        break;
    case DW_EH_PE_pcrel:
        result += startAddr;
        break;
    case DW_EH_PE_datarel:
        result += datarelBase;
        break;
    default:
        // TODO: text, function and aligned relative pointers.
        LOG_ERROR(Core_Linker, "Unsupported EH frame pointer application {:#x}", encoding);
        return std::nullopt;
    }

    if (encoding & DW_EH_PE_indirect) {
        // TODO: reading through the pointer, once it's checked to be in the module.
        LOG_ERROR(Core_Linker, "Unsupported indirect EH frame pointer {:#x}", encoding);
        return std::nullopt;
    }

    return result;
}

bool DecodeEHHdr(uintptr_t ehHdrStart, uintptr_t ehHdrEnd, EHHeaderInfo& ehHdrInfo) {
    auto p = ehHdrStart;
    // Ensure that we don't read data beyond the end of .eh_frame_hdr
    if (ehHdrEnd - ehHdrStart < 4) {
        // Don't print a message for an empty .eh_frame_hdr (this can happen if
        // the linker script defines symbols for it even in the empty case).
        if (ehHdrEnd == ehHdrStart) {
            return false;
        }
        LOG_ERROR(Core_Linker,
                  "Unsupported .eh_frame_hdr at {:#x} "
                  "need at least 4 bytes of data but only got {:#x}",
                  ehHdrStart, ehHdrEnd - ehHdrStart);
        return false;
    }

    const u8 version = get<u8>(p++);
    if (version != 1) {
        LOG_ERROR(Core_Linker, "Unsupported .eh_frame_hdr version: {:#x} at {:#x}", version,
                  ehHdrStart);
        return false;
    }

    const u8 eh_frame_ptr_enc = get<u8>(p++);
    const u8 fde_count_enc = get<u8>(p++);
    ehHdrInfo.table_enc = get<u8>(p++);

    const auto eh_frame_ptr = getEncodedP(p, ehHdrEnd, eh_frame_ptr_enc, ehHdrStart);
    if (!eh_frame_ptr) {
        return false;
    }
    ehHdrInfo.eh_frame_ptr = *eh_frame_ptr;
    if (fde_count_enc == DW_EH_PE_omit) {
        ehHdrInfo.fde_count = 0;
    } else {
        const auto fde_count = getEncodedP(p, ehHdrEnd, fde_count_enc, ehHdrStart);
        if (!fde_count) {
            return false;
        }
        ehHdrInfo.fde_count = *fde_count;
    }
    ehHdrInfo.table = p;

    return true;
}

} // namespace Dwarf
