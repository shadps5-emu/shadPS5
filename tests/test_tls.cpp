// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <thread>

#include "common/arch.h"
#include "core/tls.h"

#ifdef _WIN32
#include <windows.h>
#elif defined(__APPLE__)
#include <pthread.h>
#endif

using Core::GetTcbBase;
using Core::SetTcbBase;
using Core::Tcb;

namespace {

// A TCB as guest threads will have it: its first field points to itself.
struct TestTcb {
    Tcb tcb{};

    TestTcb() {
        tcb.tcb_self = &tcb;
        tcb.tcb_canary = 0xDEADBEEF54321ABC;
    }
};

// The TCB the way patched guest code will read it.
Tcb* ReadAsGuest() {
#ifdef _WIN32
    return static_cast<Tcb*>(TlsGetValue(Core::GetTcbKey()));
#elif defined(__APPLE__) && defined(ARCH_X86_64)
    // Patched guest code reads the pthread key's value from the thread's array at gs (step
    // 7), where pthread_getspecific finds it too.
    Tcb* tcb;
    const u64 slot_offset = u64{Core::GetTcbKey()} * sizeof(void*);
    asm volatile("movq %%gs:(%1), %0" : "=r"(tcb) : "r"(slot_offset));
    EXPECT_EQ(tcb, pthread_getspecific(Core::GetTcbKey()));
    return tcb;
#elif defined(__APPLE__)
    return static_cast<Tcb*>(pthread_getspecific(Core::GetTcbKey()));
#elif defined(ARCH_X86_64)
    // Guest fs reads become gs reads (step 4).
    Tcb* tcb;
    asm volatile("mov %%gs:0x0, %0" : "=r"(tcb));
    return tcb;
#else
    return GetTcbBase();
#endif
}

#if defined(ARCH_X86_64) && !defined(_WIN32) && !defined(__APPLE__)
u64 ReadCanaryAsGuest() {
    u64 canary;
    asm volatile("mov %%gs:0x28, %0" : "=r"(canary));
    return canary;
}
#endif

} // namespace

TEST(TlsTest, SetAndGet) {
    TestTcb t;
    SetTcbBase(&t.tcb);
    EXPECT_EQ(GetTcbBase(), &t.tcb);
    EXPECT_EQ(ReadAsGuest(), &t.tcb);
#if defined(ARCH_X86_64) && !defined(_WIN32) && !defined(__APPLE__)
    EXPECT_EQ(ReadCanaryAsGuest(), 0xDEADBEEF54321ABCu) << "fs:[0x28] as the guest reads it";
#endif

    TestTcb other;
    SetTcbBase(&other.tcb);
    EXPECT_EQ(GetTcbBase(), &other.tcb);

    SetTcbBase(nullptr);
    EXPECT_EQ(GetTcbBase(), nullptr);
}

TEST(TlsTest, NotSetOnANewThread) {
    TestTcb t;
    SetTcbBase(&t.tcb);
    Tcb* seen = &t.tcb;
    std::thread([&seen] { seen = GetTcbBase(); }).join();
    EXPECT_EQ(seen, nullptr);
    EXPECT_EQ(GetTcbBase(), &t.tcb);
    SetTcbBase(nullptr);
}

TEST(TlsTest, EachThreadItsOwn) {
    TestTcb a;
    TestTcb b;
    Tcb* seen_a = nullptr;
    Tcb* seen_b = nullptr;
    Tcb* guest_a = nullptr;
    Tcb* guest_b = nullptr;
    std::thread thread_a([&] {
        SetTcbBase(&a.tcb);
        // Let the other thread set its own in between.
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        seen_a = GetTcbBase();
        guest_a = ReadAsGuest();
        SetTcbBase(nullptr);
    });
    std::thread thread_b([&] {
        SetTcbBase(&b.tcb);
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        seen_b = GetTcbBase();
        guest_b = ReadAsGuest();
        SetTcbBase(nullptr);
    });
    thread_a.join();
    thread_b.join();
    EXPECT_EQ(seen_a, &a.tcb);
    EXPECT_EQ(seen_b, &b.tcb);
    EXPECT_EQ(guest_a, &a.tcb);
    EXPECT_EQ(guest_b, &b.tcb);
    EXPECT_EQ(GetTcbBase(), nullptr) << "the test thread never set one";
}
