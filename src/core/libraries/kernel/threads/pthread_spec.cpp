// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-10  From shadPS4's pthread_spec.cpp: thread-specific data, as libkernel keeps it. 256
//               keys from 0, each with a sequence number that a value must match to be read; a
//               thread's values are allocated on its first set. pthread_key_delete is in the
//               libkernel library too. At a thread's exit its destructors run, up to 4 rounds.

#include <algorithm>
#include <array>
#include <mutex>
#include <new>
#include "common/logging/log.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/threads/pthread.h"
#include "core/libraries/libs.h"

namespace Libraries::Kernel {

static constexpr u32 PthreadKeysMax = 256;
static constexpr u32 PthreadDestructorIterations = 4;

static std::array<PthreadKey, PthreadKeysMax> ThreadKeytable{};
static std::mutex KeytableLock;

int PS5_SYSV_ABI posix_pthread_key_create(PthreadKeyT* key, PthreadKeyDestructor destructor) {
    std::scoped_lock lk{KeytableLock};
    const auto it = std::ranges::find_if(
        ThreadKeytable, [](const PthreadKey& k) { return k.allocated.load() == 0; });
    if (it == ThreadKeytable.end()) {
        return POSIX_EAGAIN;
    }
    it->allocated = 1;
    it->destructor = destructor;
    it->seqno++;
    *key = static_cast<PthreadKeyT>(std::distance(ThreadKeytable.begin(), it));
    return 0;
}

int PS5_SYSV_ABI posix_pthread_key_delete(PthreadKeyT key) {
    if (key >= PthreadKeysMax) {
        return POSIX_EINVAL;
    }
    std::scoped_lock lk{KeytableLock};
    if (!ThreadKeytable[key].allocated) {
        return POSIX_EINVAL;
    }
    ThreadKeytable[key].allocated = 0;
    return 0;
}

void CleanupSpecific() {
    Pthread* curthread = g_curthread;
    if (curthread->specific == nullptr) {
        return;
    }

    std::unique_lock lk{KeytableLock};
    for (u32 i = 0; i < PthreadDestructorIterations && curthread->specific_data_count > 0; i++) {
        for (u32 key = 0; key < PthreadKeysMax && curthread->specific_data_count > 0; key++) {
            PthreadSpecificElem& elem = curthread->specific[key];
            if (elem.data == nullptr) {
                continue;
            }
            void* data = elem.data;
            PthreadKeyDestructor destructor = nullptr;
            // A deleted key's value, or a value of a key since recreated, has no destructor.
            if (ThreadKeytable[key].allocated && elem.seqno == ThreadKeytable[key].seqno) {
                destructor = ThreadKeytable[key].destructor;
            }
            elem.data = nullptr;
            curthread->specific_data_count--;
            if (destructor != nullptr) {
                lk.unlock();
                destructor(data);
                lk.lock();
            }
        }
    }
    delete[] curthread->specific;
    curthread->specific = nullptr;
    if (curthread->specific_data_count > 0) {
        LOG_WARNING(Lib_Kernel,
                    "Thread {} has exited with leftover thread-specific data after {} destructor "
                    "iterations",
                    curthread->name, PthreadDestructorIterations);
    }
}

int PS5_SYSV_ABI posix_pthread_setspecific(PthreadKeyT key, const void* value) {
    Pthread* curthread = g_curthread;
    if (curthread->specific == nullptr) {
        curthread->specific = new (std::nothrow) PthreadSpecificElem[PthreadKeysMax]{};
        if (curthread->specific == nullptr) {
            return POSIX_ENOMEM;
        }
    }
    if (key >= PthreadKeysMax || !ThreadKeytable[key].allocated) {
        return POSIX_EINVAL;
    }
    PthreadSpecificElem& elem = curthread->specific[key];
    if (elem.data == nullptr) {
        if (value != nullptr) {
            curthread->specific_data_count++;
        }
    } else if (value == nullptr) {
        curthread->specific_data_count--;
    }
    elem.data = const_cast<void*>(value);
    elem.seqno = ThreadKeytable[key].seqno;
    return 0;
}

void* PS5_SYSV_ABI posix_pthread_getspecific(PthreadKeyT key) {
    const Pthread* curthread = g_curthread;
    if (curthread->specific == nullptr || key >= PthreadKeysMax) {
        return nullptr;
    }
    const PthreadSpecificElem& elem = curthread->specific[key];
    if (ThreadKeytable[key].allocated && elem.seqno == ThreadKeytable[key].seqno) {
        return elem.data;
    }
    return nullptr;
}

void RegisterSpec(Core::Loader::SymbolsResolver* sym) {
    // Posix
    LIB_FUNCTION("mqULNdimTn0", "libScePosix", 1, "libkernel", posix_pthread_key_create);
    LIB_FUNCTION("6BpEZuDT7YI", "libScePosix", 1, "libkernel", posix_pthread_key_delete);
    LIB_FUNCTION("0-KXaS70xy4", "libScePosix", 1, "libkernel", posix_pthread_getspecific);
    LIB_FUNCTION("WrOLvHU0yQM", "libScePosix", 1, "libkernel", posix_pthread_setspecific);

    // Posix-Kernel
    LIB_FUNCTION("mqULNdimTn0", "libkernel", 1, "libkernel", posix_pthread_key_create);
    LIB_FUNCTION("6BpEZuDT7YI", "libkernel", 1, "libkernel", posix_pthread_key_delete);
    LIB_FUNCTION("0-KXaS70xy4", "libkernel", 1, "libkernel", posix_pthread_getspecific);
    LIB_FUNCTION("WrOLvHU0yQM", "libkernel", 1, "libkernel", posix_pthread_setspecific);

    // Prospero
    LIB_FUNCTION("geDaqgH9lTg", "libkernel", 1, "libkernel", PROSPERO(posix_pthread_key_create));
    LIB_FUNCTION("PrdHuuDekhY", "libkernel", 1, "libkernel", PROSPERO(posix_pthread_key_delete));
    LIB_FUNCTION("eoht7mQOCmo", "libkernel", 1, "libkernel", posix_pthread_getspecific);
    LIB_FUNCTION("+BzXYkqYeLE", "libkernel", 1, "libkernel", PROSPERO(posix_pthread_setspecific));
}

} // namespace Libraries::Kernel
