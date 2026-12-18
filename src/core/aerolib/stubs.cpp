// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's stubs.cpp. Every NID's stub is reused, not only those aerolib
//               knows.
//   2026-12-17  A stub's call names its caller's module and offset, and is counted for
//               LogStubCalls.
//   2026-12-18  LogStubCalls counts the functions and the callers apart.

#include <algorithm>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <xbyak/xbyak.h>

#include "common/logging/log.h"
#include "core/aerolib/aerolib.h"
#include "core/aerolib/stubs.h"
#include "core/kernel/dynlib.h"

namespace Core::AeroLib {

// Helper to provide stub implementations for missing functions
//
// This works by constructing a minimal trampoline for each new stub which then jumps to a common
// handler with its index provided as a parameter so nid info can be found

struct StubEntry {
    const NidEntry* nid = nullptr;
    std::string nid_unknown;
    std::unique_ptr<Xbyak::CodeGenerator> code;
};

static std::vector<StubEntry> g_stub_entries;
static std::mutex g_stub_mutex;

// How many times each caller module called each stub. Timed, so a crash report can't wait on a
// thread the crash stopped.
static std::map<std::pair<std::string, u64>, u64> g_stub_calls;
static std::timed_mutex g_stub_calls_mutex;

constexpr const char* OUTSIDE_MODULES = "outside the modules";

static u64 PS5_SYSV_ABI CommonStub(u64 index) {
    const auto& e = g_stub_entries[index];
    // The stub is jumped to, so this is the game's return address: in its caller, unless the
    // caller jumped to the import itself, and then in the caller's caller.
    const auto return_address = reinterpret_cast<VAddr>(__builtin_return_address(0));
    const auto* module = CurProc().p_dynlib.GetLibByAddr(return_address, 7);
    const std::string module_name = module != nullptr ? module->name : OUTSIDE_MODULES;
    const std::string caller = module != nullptr ? fmt::format("{}+{:#x}", module->name,
                                                               return_address - module->image_base)
                                                 : fmt::format("{:#x}", return_address);
    if (e.nid) {
        LOG_ERROR(Core, "Stub: {} (nid: {}) called from {}", e.nid->name, e.nid->nid, caller);
    } else {
        LOG_ERROR(Core, "Stub: Unknown (nid: {}) called from {}", e.nid_unknown, caller);
    }
    {
        std::scoped_lock lock{g_stub_calls_mutex};
        g_stub_calls[{module_name, index}]++;
    }
    return 0;
}

void LogStubCalls() {
    std::unique_lock lock{g_stub_calls_mutex, std::defer_lock};
    if (!lock.try_lock_for(std::chrono::milliseconds(100))) {
        LOG_WARNING(Core, "The stub calls can't be counted now");
        return;
    }
    if (g_stub_calls.empty()) {
        LOG_INFO(Core, "No stubs were called");
        return;
    }
    // By module, then most called first.
    std::vector<std::pair<std::pair<std::string, u64>, u64>> calls(g_stub_calls.begin(),
                                                                   g_stub_calls.end());
    std::ranges::stable_sort(calls, [](const auto& a, const auto& b) {
        return a.first.first != b.first.first ? a.first.first < b.first.first : a.second > b.second;
    });
    u64 total = 0;
    std::set<u64> functions;
    std::set<std::string_view> callers;
    for (const auto& call : calls) {
        total += call.second;
        functions.insert(call.first.second);
        callers.insert(call.first.first);
    }
    std::scoped_lock entries{g_stub_mutex};
    const auto count = [](u64 n, std::string_view what) {
        return fmt::format("{} {}{}", n, what, n == 1 ? "" : "s");
    };
    LOG_WARNING(Core, "Stub calls: {} of {} from {}, by caller", count(total, "call"),
                count(functions.size(), "function"), count(callers.size(), "caller"));
    for (const auto& [key, count] : calls) {
        const auto& e = g_stub_entries[key.second];
        LOG_WARNING(Core, "  {}: {} ({}) x{}", key.first, e.nid ? e.nid->name : "Unknown",
                    e.nid ? e.nid->nid : e.nid_unknown.c_str(), count);
    }
}

void ResetStubCalls() {
    std::scoped_lock lock{g_stub_calls_mutex};
    g_stub_calls.clear();
}

u64 GetStub(const char* nid) {
    std::scoped_lock lock{g_stub_mutex};

    if (g_stub_entries.empty()) {
        g_stub_entries.reserve(500);
    }

    const u64 index = g_stub_entries.size();

    StubEntry e;
    if (const auto* entry = FindByNid(nid)) {
        if (auto const& it = std::ranges::find_if(
                g_stub_entries, [entry](StubEntry const& en) { return en.nid && en.nid == entry; });
            it != g_stub_entries.end()) {
            return reinterpret_cast<u64>(it->code->getCode());
        }
        e.nid = entry;
    } else {
        // shadPS4 makes a new stub for an unknown NID each time: for every relocation, on every
        // pass.
        if (auto const& it = std::ranges::find_if(
                g_stub_entries,
                [nid](StubEntry const& en) { return !en.nid && en.nid_unknown == nid; });
            it != g_stub_entries.end()) {
            return reinterpret_cast<u64>(it->code->getCode());
        }
        e.nid_unknown = nid;
    }

    e.code = std::make_unique<Xbyak::CodeGenerator>(32, Xbyak::AutoGrow);
    e.code->mov(e.code->rdi, index);
    e.code->mov(e.code->rax, reinterpret_cast<u64>(&CommonStub));
    e.code->jmp(e.code->rax);
    e.code->ready();

    g_stub_entries.push_back(std::move(e));
    return reinterpret_cast<u64>(g_stub_entries.back().code->getCode());
}

} // namespace Core::AeroLib
