// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-27  Bigger stacks for the fibers of libSceFiber.

#include <memory>
#include <mutex>
#include <new>
#include <unordered_map>
#include <utility>

#include "common/logging/log.h"
#include "core/fiber_stacks.h"

namespace Core::FiberStacks {

namespace {

constexpr u64 SMALL_STACK = 128 * 1024;
constexpr u64 HOST_STACK = 128 * 1024;
constexpr u64 STACK_ALIGNMENT = 16;

struct StackDeleter {
    void operator()(u8* stack) const {
        ::operator delete(stack, std::align_val_t{STACK_ALIGNMENT});
    }
};
using Stack = std::unique_ptr<u8, StackDeleter>;

std::mutex g_mutex;
// By their fibers.
std::unordered_map<const void*, Stack> g_stacks;

// The arguments up to the stack's size are the same for both functions that make a fiber.
using InitializeFn = s32(PS5_SYSV_ABI*)(void* fiber, const char* name, void* entry, u64 argument,
                                        void* stack, u64 stack_size, const void* option,
                                        u32 build_version);
using InitializeWithFlagsFn = s32(PS5_SYSV_ABI*)(void* fiber, const char* name, void* entry,
                                                 u64 argument, void* stack, u64 stack_size,
                                                 const void* option, u32 flags, u32 build_version);
using FinalizeFn = s32(PS5_SYSV_ABI*)(void* fiber);

InitializeFn g_initialize;
InitializeWithFlagsFn g_initialize_with_flags;
FinalizeFn g_finalize;

// Makes a fiber with initialize, which takes the stack and its size.
template <typename Initialize>
s32 InitializeWithStack(void* fiber, void* game_stack, u64 game_stack_size,
                        Initialize&& initialize) {
    // libSceFiber checks the arguments, so what it would refuse goes to it as it is. A fiber can
    // be without a stack of its own.
    constexpr u64 MIN_STACK = 512;
    if (game_stack == nullptr || reinterpret_cast<u64>(game_stack) % STACK_ALIGNMENT != 0 ||
        game_stack_size < MIN_STACK || game_stack_size % STACK_ALIGNMENT != 0 ||
        game_stack_size >= SMALL_STACK) {
        return initialize(game_stack, game_stack_size);
    }
    const u64 size = game_stack_size + HOST_STACK;
    Stack stack{static_cast<u8*>(::operator new(size, std::align_val_t{STACK_ALIGNMENT}))};
    const s32 result = initialize(stack.get(), size);
    if (result == 0) {
        LOG_DEBUG(Core, "fiber = {}, stack = {}, size = {:#x} in place of {:#x}", fiber,
                  static_cast<void*>(stack.get()), size, game_stack_size);
        std::scoped_lock lock{g_mutex};
        // The game can make a fiber anew without letting the old one go.
        g_stacks[fiber] = std::move(stack);
    }
    return result;
}

s32 PS5_SYSV_ABI Initialize(void* fiber, const char* name, void* entry, u64 argument, void* stack,
                            u64 stack_size, const void* option, u32 build_version) {
    return InitializeWithStack(fiber, stack, stack_size, [&](void* new_stack, u64 new_size) {
        return g_initialize(fiber, name, entry, argument, new_stack, new_size, option,
                            build_version);
    });
}

s32 PS5_SYSV_ABI InitializeWithFlags(void* fiber, const char* name, void* entry, u64 argument,
                                     void* stack, u64 stack_size, const void* option, u32 flags,
                                     u32 build_version) {
    return InitializeWithStack(fiber, stack, stack_size, [&](void* new_stack, u64 new_size) {
        return g_initialize_with_flags(fiber, name, entry, argument, new_stack, new_size, option,
                                       flags, build_version);
    });
}

s32 PS5_SYSV_ABI Finalize(void* fiber) {
    // Taken first: once the fiber is let go, another thread can make one in the same place.
    Stack stack;
    {
        std::scoped_lock lock{g_mutex};
        if (auto node = g_stacks.extract(fiber); !node.empty()) {
            stack = std::move(node.mapped());
        }
    }
    const s32 result = g_finalize(fiber);
    if (result != 0 && stack) {
        // The fiber stays, as one that runs does.
        std::scoped_lock lock{g_mutex};
        g_stacks[fiber] = std::move(stack);
    }
    return result;
}

template <typename Function>
VAddr Wrap(Function& original, Function wrapper, VAddr address) {
    original = reinterpret_cast<Function>(address);
    return reinterpret_cast<VAddr>(wrapper);
}

} // namespace

VAddr Hook(std::string_view nid, VAddr address) {
    if (address == 0) {
        return address;
    }
    if (nid == "hVYD7Ou2pCQ") {
        return Wrap(g_initialize, &Initialize, address);
    }
    if (nid == "7+OJIpko9RY") {
        return Wrap(g_initialize_with_flags, &InitializeWithFlags, address);
    }
    if (nid == "JeNX5F-NzQU") {
        return Wrap(g_finalize, &Finalize, address);
    }
    return address;
}

void Reset() {
    std::scoped_lock lock{g_mutex};
    g_stacks.clear();
}

} // namespace Core::FiberStacks
