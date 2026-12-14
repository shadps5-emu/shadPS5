// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-13  From shadPS4's thread.h: NativeThread, for the game's main thread. Windows'
//               ThreadFunc is spelled without DWORD, so this header needs no windows.h.
//   2026-12-13  shadPS5's Join, for guest threads.

#pragma once

#include "common/types.h"

namespace Libraries::Kernel {
struct PthreadAttr;
} // namespace Libraries::Kernel

namespace Core {
#ifdef WIN32
// DWORD (*)(void*), as CreateThread takes it.
using ThreadFunc = unsigned long (*)(void*);
#else
using ThreadFunc = void* (*)(void*);
#endif

struct NativeStack {
    void* stack_pointer;
    void* stack_limit;
    void* stack_base;
};

class NativeThread {
public:
    NativeThread();
    ~NativeThread();

    int Create(ThreadFunc func, void* arg, const NativeStack* stack = nullptr);
    void Exit();

    /// Waits for the host thread to end, once it is exiting, and lets it go.
    void Join();

    void Initialize();

    uintptr_t GetHandle() {
        return reinterpret_cast<uintptr_t>(native_handle);
    }

    u64 GetTid() {
        return tid;
    }

private:
#ifdef _WIN64
    void* native_handle;
#else
    uintptr_t native_handle;
    void* sig_stack_ptr = nullptr;
#endif
    u64 tid;
};

} // namespace Core
