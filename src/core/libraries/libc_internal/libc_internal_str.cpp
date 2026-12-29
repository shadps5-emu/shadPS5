// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  strlen, from libc_internal.cpp, shadPS4's strchr, strncmp and strncpy, and the
//               others that libSceHttp imports. Results are the PS5's libSceLibcInternal's:
//               bcmp's 1, strncasecmp's -1 and 1, and strtoll's end and errno.
//   2026-12-29  strcasecmp, which libSceHttp2 imports.

#include <algorithm>
#include <cstring>
#include <limits>

#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/libc_internal/libc_internal.h"
#include "core/libraries/libs.h"

namespace Libraries::LibcInternal {

// The "C" locale's, whatever the host's is.
static int ToLower(char c) {
    const int value = static_cast<u8>(c);
    return value >= 'A' && value <= 'Z' ? value - 'A' + 'a' : value;
}

static bool IsSpace(char c) {
    return c == ' ' || (c >= '\t' && c <= '\r');
}

size_t PS5_SYSV_ABI internal_strlen(const char* str) {
    return std::strlen(str);
}

static s32 PS5_SYSV_ABI internal_bcmp(const void* s1, const void* s2, size_t n) {
    return std::memcmp(s1, s2, n) != 0 ? 1 : 0;
}

static size_t PS5_SYSV_ABI internal_strnlen(const char* str, size_t max) {
    size_t length = 0;
    while (length < max && str[length] != '\0') {
        ++length;
    }
    return length;
}

static const char* PS5_SYSV_ABI internal_strchr(const char* str, int c) {
    return std::strchr(str, c);
}

static const char* PS5_SYSV_ABI internal_strrchr(const char* str, int c) {
    return std::strrchr(str, c);
}

static s32 PS5_SYSV_ABI internal_strncmp(const char* s1, const char* s2, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        const int difference = static_cast<u8>(s1[i]) - static_cast<u8>(s2[i]);
        if (difference != 0 || s1[i] == '\0') {
            return difference;
        }
    }
    return 0;
}

static s32 PS5_SYSV_ABI internal_strncasecmp(const char* s1, const char* s2, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        const int c1 = ToLower(s1[i]);
        const int c2 = ToLower(s2[i]);
        if (c1 != c2) {
            return c1 < c2 ? -1 : 1;
        }
        if (c1 == '\0') {
            break;
        }
    }
    return 0;
}

static s32 PS5_SYSV_ABI internal_strcasecmp(const char* s1, const char* s2) {
    return internal_strncasecmp(s1, s2, std::numeric_limits<size_t>::max());
}

static char* PS5_SYSV_ABI internal_strncpy(char* dest, const char* src, size_t n) {
    const size_t length = internal_strnlen(src, n);
    std::memcpy(dest, src, length);
    std::memset(dest + length, 0, n - length);
    return dest;
}

static char* PS5_SYSV_ABI internal_strncat(char* dest, const char* src, size_t n) {
    char* const end = dest + std::strlen(dest);
    const size_t length = internal_strnlen(src, n);
    std::memcpy(end, src, length);
    end[length] = '\0';
    return dest;
}

static size_t PS5_SYSV_ABI internal_strlcpy(char* dest, const char* src, size_t size) {
    const size_t length = std::strlen(src);
    if (size != 0) {
        const size_t copied = std::min(length, size - 1);
        std::memcpy(dest, src, copied);
        dest[copied] = '\0';
    }
    return length;
}

static size_t PS5_SYSV_ABI internal_strlcat(char* dest, const char* src, size_t size) {
    const size_t length = internal_strnlen(dest, size);
    return length + internal_strlcpy(dest + length, src, size - length);
}

static const char* PS5_SYSV_ABI internal_strnstr(const char* str, const char* find, size_t n) {
    const size_t find_length = std::strlen(find);
    const size_t length = internal_strnlen(str, n);
    for (size_t i = 0; i + find_length <= length; ++i) {
        if (std::memcmp(str + i, find, find_length) == 0) {
            return str + i;
        }
    }
    return nullptr;
}

static s64 PS5_SYSV_ABI internal_strtoll(const char* str, const char** end, s32 base) {
    const auto finish = [&](const char* at, s64 value) {
        if (end != nullptr) {
            *end = at;
        }
        return value;
    };
    const auto digit_of = [](char c) -> u32 {
        const int lower = ToLower(c);
        if (lower >= '0' && lower <= '9') {
            return lower - '0';
        }
        return lower >= 'a' && lower <= 'z' ? lower - 'a' + 10 : 36;
    };

    const char* at = str;
    while (IsSpace(*at)) {
        ++at;
    }
    const bool negative = *at == '-';
    if (*at == '-' || *at == '+') {
        ++at;
    }
    if (IsSpace(*at) || *at == '-' || *at == '+') {
        return finish(str, 0);
    }
    if (base < 0 || base == 1 || base > 36) {
        *Kernel::__Error() = POSIX_EINVAL;
        return finish(str, 0);
    }
    const bool hex_prefix = at[0] == '0' && ToLower(at[1]) == 'x';
    if (base == 0) {
        base = hex_prefix ? 16 : *at == '0' ? 8 : 10;
    }
    if (base == 16 && hex_prefix) {
        at += 2;
    }
    if (digit_of(*at) >= static_cast<u32>(base)) {
        // Also after a lone "0x", where other libcs end behind the 0.
        return finish(str, 0);
    }

    constexpr u64 max = std::numeric_limits<s64>::max();
    const u64 limit = negative ? max + 1 : max;
    u64 value = 0;
    bool overflow = false;
    for (u32 digit; (digit = digit_of(*at)) < static_cast<u32>(base); ++at) {
        overflow |= value > (limit - digit) / base;
        value = value * base + digit;
    }
    if (overflow) {
        *Kernel::__Error() = POSIX_ERANGE;
        value = limit;
    }
    return finish(at, static_cast<s64>(negative ? 0 - value : value));
}

void RegisterStr(HleLibraryDefinition& lib) {
    lib.Export<&internal_strlen>("j4ViWNHEgww");
    lib.Export<&internal_bcmp>("5TjaJwkLWxE");
    lib.Export<&internal_strnlen>("5jNubw4vlAA");
    lib.Export<&internal_strchr>("ob5xAW4ln-0");
    lib.Export<&internal_strrchr>("9yDWMxEFdJU");
    lib.Export<&internal_strncmp>("aesyjrHVWy4");
    lib.Export<&internal_strcasecmp>("AV6ipCNa4Rw");
    lib.Export<&internal_strncasecmp>("pXvbDfchu6k");
    lib.Export<&internal_strncpy>("6sJWiWSRuqk");
    lib.Export<&internal_strncat>("kHg45qPC6f0");
    lib.Export<&internal_strlcpy>("SfQIZcqvvms");
    lib.Export<&internal_strlcat>("ByfjUZsWiyg");
    lib.Export<&internal_strnstr>("Xnrfb2-WhVw");
    lib.Export<&internal_strtoll>("VOBg+iNwB-4");
}

} // namespace Libraries::LibcInternal
