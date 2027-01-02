// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-13  From shadPS4's host_call.h: the wrapper HLE functions are called through, which
//   keeps
//               the guest caller's address for the linker, in place of HOST_CALL.
//   2027-01-01  A thread leaving an HLE function runs the exception handler it was interrupted for.

#pragma once

#include <type_traits>

#include "common/scope_exit.h"
#include "common/types.h"
#include "core/libraries/kernel/prospero_error.h"
#include "core/libraries/kernel/sync/interrupt.h"

namespace Core {

/// Return address of the most recent guest call into an HLE function on this thread.
inline thread_local VAddr g_guest_caller_address{};
inline thread_local VAddr g_host_import_target{};

template <auto f, bool posix_to_prospero = false>
struct HostCallWrapperImpl;

template <class ReturnType, class... Args, PS5_SYSV_ABI ReturnType (*func)(Args...),
          bool posix_to_prospero>
struct HostCallWrapperImpl<func, posix_to_prospero> {
    static ReturnType PS5_SYSV_ABI wrap(Args... args) {
        const bool from_guest = g_host_import_target != reinterpret_cast<VAddr>(&wrap);
        // Last, once none of the function's locks is held.
        SCOPE_EXIT {
            if (from_guest) {
                Libraries::Kernel::CheckInterrupt();
            }
        };
        const VAddr previous_caller = g_guest_caller_address;
        if (from_guest) {
            g_guest_caller_address = reinterpret_cast<VAddr>(__builtin_return_address(0));
        }
        SCOPE_EXIT {
            g_guest_caller_address = previous_caller;
        };

        if constexpr (std::is_void_v<ReturnType>) {
            func(args...);
        } else {
            const ReturnType result = func(args...);
            if constexpr (posix_to_prospero) {
                static_assert(std::is_integral_v<ReturnType>,
                              "POSIX-to-Prospero conversion requires an integer result");
                if (result != 0) {
                    return static_cast<ReturnType>(static_cast<u32>(result) +
                                                   PROSPERO_KERNEL_ERROR_UNKNOWN);
                }
            }
            return result;
        }
    }
};

} // namespace Core

template <auto function, bool posix_to_prospero = false>
u64 HleFunctionAddress() {
    using Wrapper = Core::HostCallWrapperImpl<function, posix_to_prospero>;
    return reinterpret_cast<u64>(&Wrapper::wrap);
}
