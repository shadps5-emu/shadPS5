// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-11-24  From shadPS4's signal_context.cpp, with IncrementRip from its cpu_patches.cpp.
//               GetRegisters is shadPS5's, for crash reports.
//   2026-12-26  SetTsc.
//   2026-12-28  GetXmmPointer, from shadPS4's.

#include "common/arch.h"
#include "common/signal_context.h"

#ifdef _WIN32
#include <windows.h>
#elif defined(__FreeBSD__)
#include <machine/npx.h>
#include <sys/ucontext.h>
#else
#include <sys/ucontext.h>
#endif

namespace Common {

void* GetRip(void* ctx) {
#if defined(_WIN32)
    return (void*)((EXCEPTION_POINTERS*)ctx)->ContextRecord->Rip;
#elif defined(__APPLE__) && defined(ARCH_X86_64)
    return (void*)((ucontext_t*)ctx)->uc_mcontext->__ss.__rip;
#elif defined(__APPLE__) && defined(ARCH_ARM64)
    return (void*)((ucontext_t*)ctx)->uc_mcontext->__ss.__pc;
#elif defined(__FreeBSD__)
    return (void*)((ucontext_t*)ctx)->uc_mcontext.mc_rip;
#elif defined(ARCH_X86_64)
    return (void*)((ucontext_t*)ctx)->uc_mcontext.gregs[REG_RIP];
#else
#error "Unsupported architecture"
#endif
}

void* GetXmmPointer(void* ctx, u32 index) {
#if defined(_WIN32)
    return &((EXCEPTION_POINTERS*)ctx)->ContextRecord->Xmm0 + index;
#elif defined(__APPLE__) && defined(ARCH_X86_64)
    return &((ucontext_t*)ctx)->uc_mcontext->__fs.__fpu_xmm0 + index;
#elif defined(__FreeBSD__)
    auto* fpu = reinterpret_cast<savefpu*>(((ucontext_t*)ctx)->uc_mcontext.mc_fpstate);
    return &fpu->sv_xmm[index];
#elif defined(ARCH_X86_64)
    return &((ucontext_t*)ctx)->uc_mcontext.fpregs->_xmm[index];
#else
#error "Unsupported architecture"
#endif
}

void IncrementRip(void* ctx, u64 length) {
#if defined(_WIN32)
    EXCEPTION_POINTERS* ctx_win = (EXCEPTION_POINTERS*)ctx;
    ctx_win->ContextRecord->Rip += length;
#elif defined(__APPLE__) && defined(ARCH_X86_64)
    ucontext_t* ctx_apple = (ucontext_t*)ctx;
    ctx_apple->uc_mcontext->__ss.__rip += length;
#elif defined(__FreeBSD__)
    ucontext_t* ctx_freebsd = (ucontext_t*)ctx;
    ctx_freebsd->uc_mcontext.mc_rip += length;
#elif defined(ARCH_X86_64)
    ucontext_t* ctx_generic = (ucontext_t*)ctx;
    ctx_generic->uc_mcontext.gregs[REG_RIP] += length;
#else
#error "Unsupported architecture"
#endif
}

bool IsWriteError(void* ctx) {
#if defined(_WIN32)
    return ((EXCEPTION_POINTERS*)ctx)->ExceptionRecord->ExceptionInformation[0] == 1;
#elif defined(__APPLE__) && defined(ARCH_X86_64)
    return ((ucontext_t*)ctx)->uc_mcontext->__es.__err & 0x2;
#elif defined(__APPLE__) && defined(ARCH_ARM64)
    return ((ucontext_t*)ctx)->uc_mcontext->__es.__esr & 0x40;
#elif defined(__FreeBSD__) && defined(ARCH_X86_64)
    return ((ucontext_t*)ctx)->uc_mcontext.mc_err & 0x2;
#elif defined(ARCH_X86_64)
    return ((ucontext_t*)ctx)->uc_mcontext.gregs[REG_ERR] & 0x2;
#else
#error "Unsupported architecture"
#endif
}

bool IsExecuteError(void* ctx) {
#if defined(_WIN32)
    return ((EXCEPTION_POINTERS*)ctx)->ExceptionRecord->ExceptionInformation[0] == 0xf;
#elif defined(__APPLE__) && defined(ARCH_X86_64)
    return ((ucontext_t*)ctx)->uc_mcontext->__es.__err & 0x10;
#elif defined(__FreeBSD__) && defined(ARCH_X86_64)
    return ((ucontext_t*)ctx)->uc_mcontext.mc_err & 0x10;
#elif defined(ARCH_X86_64)
    return ((ucontext_t*)ctx)->uc_mcontext.gregs[REG_ERR] & 0x10;
#else
#error "Unsupported architecture"
#endif
}

Registers GetRegisters(void* ctx) {
#if defined(_WIN32)
    const CONTEXT& c = *((EXCEPTION_POINTERS*)ctx)->ContextRecord;
    return {c.Rax, c.Rbx, c.Rcx, c.Rdx, c.Rsi, c.Rdi, c.Rbp, c.Rsp, c.R8,
            c.R9,  c.R10, c.R11, c.R12, c.R13, c.R14, c.R15, c.Rip};
#elif defined(__APPLE__) && defined(ARCH_X86_64)
    const auto& s = ((ucontext_t*)ctx)->uc_mcontext->__ss;
    return {s.__rax, s.__rbx, s.__rcx, s.__rdx, s.__rsi, s.__rdi, s.__rbp, s.__rsp, s.__r8,
            s.__r9,  s.__r10, s.__r11, s.__r12, s.__r13, s.__r14, s.__r15, s.__rip};
#elif defined(__FreeBSD__) && defined(ARCH_X86_64)
    const auto& m = ((ucontext_t*)ctx)->uc_mcontext;
    return {(u64)m.mc_rax, (u64)m.mc_rbx, (u64)m.mc_rcx, (u64)m.mc_rdx, (u64)m.mc_rsi,
            (u64)m.mc_rdi, (u64)m.mc_rbp, (u64)m.mc_rsp, (u64)m.mc_r8,  (u64)m.mc_r9,
            (u64)m.mc_r10, (u64)m.mc_r11, (u64)m.mc_r12, (u64)m.mc_r13, (u64)m.mc_r14,
            (u64)m.mc_r15, (u64)m.mc_rip};
#elif defined(ARCH_X86_64)
    const auto* g = ((ucontext_t*)ctx)->uc_mcontext.gregs;
    return {(u64)g[REG_RAX], (u64)g[REG_RBX], (u64)g[REG_RCX], (u64)g[REG_RDX], (u64)g[REG_RSI],
            (u64)g[REG_RDI], (u64)g[REG_RBP], (u64)g[REG_RSP], (u64)g[REG_R8],  (u64)g[REG_R9],
            (u64)g[REG_R10], (u64)g[REG_R11], (u64)g[REG_R12], (u64)g[REG_R13], (u64)g[REG_R14],
            (u64)g[REG_R15], (u64)g[REG_RIP]};
#else
    return {.rip = (u64)GetRip(ctx)};
#endif
}

void SetTsc(void* ctx, u64 tsc, const u32* cpu) {
    const auto set = [&](auto& rax, auto& rdx, auto& rcx) {
        rax = static_cast<u32>(tsc);
        rdx = static_cast<u32>(tsc >> 32);
        if (cpu != nullptr) {
            rcx = *cpu;
        }
    };
#if defined(_WIN32)
    CONTEXT& c = *((EXCEPTION_POINTERS*)ctx)->ContextRecord;
    set(c.Rax, c.Rdx, c.Rcx);
#elif defined(__APPLE__) && defined(ARCH_X86_64)
    auto& s = ((ucontext_t*)ctx)->uc_mcontext->__ss;
    set(s.__rax, s.__rdx, s.__rcx);
#elif defined(__FreeBSD__) && defined(ARCH_X86_64)
    auto& m = ((ucontext_t*)ctx)->uc_mcontext;
    set(m.mc_rax, m.mc_rdx, m.mc_rcx);
#elif defined(ARCH_X86_64)
    auto* g = ((ucontext_t*)ctx)->uc_mcontext.gregs;
    set(g[REG_RAX], g[REG_RDX], g[REG_RCX]);
#else
#error "Unsupported architecture"
#endif
}

} // namespace Common
