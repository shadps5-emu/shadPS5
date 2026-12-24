// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  Copied from shadPS4 Emulator Project, with 64-bit types in place of long, which is
//               32-bit on Windows, vaArgLongDouble, and the stack found from the frame.

#pragma once

#include <cmath>
#include <cstddef>
#include <cstring>

#include "common/arch.h"
#include "common/types.h"

#ifdef ARCH_X86_64
#include <xmmintrin.h>
#else
// FIXME
typedef __int128 __m128;
#endif

// Where the caller put the arguments that aren't in registers: behind the return address. The
// address of a parameter could be that of a copy.
#ifdef _MSC_VER
#include <intrin.h>
#define VA_STACK_ARGS() (static_cast<u64*>(_AddressOfReturnAddress()) + 1)
#else
#define VA_STACK_ARGS() (static_cast<u64*>(__builtin_frame_address(0)) + 2)
#endif

#define VA_ARGS                                                                                    \
    uint64_t rdi, uint64_t rsi, uint64_t rdx, uint64_t rcx, uint64_t r8, uint64_t r9, __m128 xmm0, \
        __m128 xmm1, __m128 xmm2, __m128 xmm3, __m128 xmm4, __m128 xmm5, __m128 xmm6, __m128 xmm7

#define VA_CTX(ctx)                                                                                \
    alignas(16)::Common::VaCtx ctx{};                                                              \
    (ctx).reg_save_area.gp[0] = rdi;                                                               \
    (ctx).reg_save_area.gp[1] = rsi;                                                               \
    (ctx).reg_save_area.gp[2] = rdx;                                                               \
    (ctx).reg_save_area.gp[3] = rcx;                                                               \
    (ctx).reg_save_area.gp[4] = r8;                                                                \
    (ctx).reg_save_area.gp[5] = r9;                                                                \
    (ctx).reg_save_area.fp[0] = xmm0;                                                              \
    (ctx).reg_save_area.fp[1] = xmm1;                                                              \
    (ctx).reg_save_area.fp[2] = xmm2;                                                              \
    (ctx).reg_save_area.fp[3] = xmm3;                                                              \
    (ctx).reg_save_area.fp[4] = xmm4;                                                              \
    (ctx).reg_save_area.fp[5] = xmm5;                                                              \
    (ctx).reg_save_area.fp[6] = xmm6;                                                              \
    (ctx).reg_save_area.fp[7] = xmm7;                                                              \
    (ctx).va_list.reg_save_area = &(ctx).reg_save_area;                                            \
    (ctx).va_list.gp_offset = offsetof(::Common::VaRegSave, gp);                                   \
    (ctx).va_list.fp_offset = offsetof(::Common::VaRegSave, fp);                                   \
    (ctx).va_list.overflow_arg_area = VA_STACK_ARGS();

namespace Common {

// https://stackoverflow.com/questions/4958384/what-is-the-format-of-the-x86-64-va-list-structure

struct VaList {
    u32 gp_offset;
    u32 fp_offset;
    void* overflow_arg_area;
    void* reg_save_area;
};

struct VaRegSave {
    u64 gp[6];
    __m128 fp[8];
};

struct VaCtx {
    VaRegSave reg_save_area;
    VaList va_list;
};

template <class T, uint32_t Size>
T vaArgRegSaveAreaGp(VaList* l) {
    auto* addr = reinterpret_cast<T*>(static_cast<u8*>(l->reg_save_area) + l->gp_offset);
    l->gp_offset += Size;
    return *addr;
}

template <class T, u64 Align, u64 Size>
T vaArgOverflowArgArea(VaList* l) {
    auto ptr = ((reinterpret_cast<u64>(l->overflow_arg_area) + (Align - 1)) & ~(Align - 1));
    auto* addr = reinterpret_cast<T*>(ptr);
    l->overflow_arg_area = reinterpret_cast<void*>(ptr + Size);
    return *addr;
}

template <class T, uint32_t Size>
T vaArgRegSaveAreaFp(VaList* l) {
    auto* addr = reinterpret_cast<T*>(static_cast<u8*>(l->reg_save_area) + l->fp_offset);
    l->fp_offset += Size;
    return *addr;
}

inline s64 vaArgInteger64(VaList* l) {
    if (l->gp_offset <= 40) {
        return vaArgRegSaveAreaGp<s64, 8>(l);
    }
    return vaArgOverflowArgArea<s64, 1, 8>(l);
}

inline s32 vaArgInteger(VaList* l) {
    return static_cast<s32>(vaArgInteger64(l));
}

inline double vaArgDouble(VaList* l) {
    if (l->fp_offset <= 160) {
        return vaArgRegSaveAreaFp<double, 16>(l);
    }
    return vaArgOverflowArgArea<double, 1, 8>(l);
}

// The guest's long double has 80 bits, and is always on the stack. Not every host has the type.
inline double vaArgLongDouble(VaList* l) {
    struct X87 {
        u64 mantissa;
        u16 sign_and_exponent;
        u16 padding[3];
    };
    const auto value = vaArgOverflowArgArea<X87, 16, 16>(l);
    const int exponent = value.sign_and_exponent & 0x7fff;
    double result{};
    if (exponent == 0x7fff) {
        result = (value.mantissa << 1) == 0 ? HUGE_VAL : std::nan("");
    } else {
        result = std::ldexp(static_cast<double>(value.mantissa), exponent - 16383 - 63);
    }
    return (value.sign_and_exponent & 0x8000) != 0 ? -result : result;
}

template <class T>
T* vaArgPtr(VaList* l) {
    return reinterpret_cast<T*>(vaArgInteger64(l));
}

} // namespace Common
