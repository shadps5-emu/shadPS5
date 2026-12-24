// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-24  snprintf, vsnprintf, printf, puts and putchar. The host formats each conversion,
//               with the guest's argument. Wide strings, %n and positions (%1$d) aren't handled.
//               The PS5's libSceLibcInternal rounds a half up and prints 17 digits at most, then
//               zeros.

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#include "common/logging/log.h"
#include "common/va_ctx.h"
#include "core/libraries/kernel/file_system.h"
#include "core/libraries/libc_internal/libc_internal.h"
#include "core/libraries/libs.h"

namespace Libraries::LibcInternal {

template <typename T>
static void AppendHost(std::string& out, const std::string& spec, T value) {
    const int length = std::snprintf(nullptr, 0, spec.c_str(), value);
    if (length <= 0) {
        return;
    }
    const size_t start = out.size();
    // And the terminator, which snprintf writes.
    out.resize(start + length + 1);
    std::snprintf(out.data() + start, length + 1, spec.c_str(), value);
    out.pop_back();
}

static void AppendPadded(std::string& out, std::string_view text, s64 width, bool left) {
    const size_t padding = width > static_cast<s64>(text.size()) ? width - text.size() : 0;
    out.append(left ? 0 : padding, ' ');
    out.append(text);
    out.append(left ? padding : 0, ' ');
}

static std::string Format(const char* format, Common::VaList* args) {
    std::string out;
    const auto number = [&](const char*& at) -> s64 {
        if (*at == '*') {
            ++at;
            return Common::vaArgInteger(args);
        }
        s64 value = 0;
        for (; *at >= '0' && *at <= '9'; ++at) {
            value = std::min<s64>(value * 10 + (*at - '0'), 0x7fffffff);
        }
        return value;
    };

    while (*format != '\0') {
        if (*format != '%') {
            const size_t length = std::strcspn(format, "%");
            out.append(format, length);
            format += length;
            continue;
        }
        const char* at = format + 1;
        std::string flags;
        while (*at != '\0' && std::strchr("-+ #0", *at) != nullptr) {
            flags.push_back(*at++);
        }
        s64 width = number(at);
        if (width < 0) {
            flags.push_back('-');
            width = -width;
        }
        s64 precision = -1;
        if (*at == '.') {
            ++at;
            precision = number(at);
        }
        const char* const length_begin = at;
        while (*at != '\0' && std::strchr("hljztL", *at) != nullptr) {
            ++at;
        }
        const std::string_view length{length_begin, at};
        const bool left = flags.find('-') != std::string::npos;

        std::string spec = "%" + flags;
        if (width != 0) {
            spec += std::to_string(width);
        }
        if (precision >= 0) {
            spec += "." + std::to_string(precision);
        }

        switch (const char conversion = *at; conversion) {
        case '%':
            AppendPadded(out, "%", width, left);
            break;
        case 'd':
        case 'i': {
            s64 value = Common::vaArgInteger64(args);
            if (length.empty()) {
                value = static_cast<s32>(value);
            } else if (length == "h") {
                value = static_cast<s16>(value);
            } else if (length == "hh") {
                value = static_cast<s8>(value);
            }
            AppendHost(out, spec + "lld", static_cast<long long>(value));
            break;
        }
        case 'u':
        case 'o':
        case 'x':
        case 'X': {
            u64 value = static_cast<u64>(Common::vaArgInteger64(args));
            if (length.empty()) {
                value = static_cast<u32>(value);
            } else if (length == "h") {
                value = static_cast<u16>(value);
            } else if (length == "hh") {
                value = static_cast<u8>(value);
            }
            AppendHost(out, spec + "ll" + conversion, static_cast<unsigned long long>(value));
            break;
        }
        case 'p':
            AppendHost(out, spec + "llx",
                       static_cast<unsigned long long>(Common::vaArgInteger64(args)));
            break;
        case 'a':
        case 'A':
        case 'e':
        case 'E':
        case 'f':
        case 'F':
        case 'g':
        case 'G':
            AppendHost(out, spec + conversion,
                       length == "L" ? Common::vaArgLongDouble(args) : Common::vaArgDouble(args));
            break;
        case 'c': {
            const char value = static_cast<char>(Common::vaArgInteger(args));
            AppendPadded(out, {&value, 1}, width, left);
            break;
        }
        case 's': {
            if (length == "l") {
                LOG_ERROR(Lib_LibcInternal, "Wide strings aren't handled");
                Common::vaArgInteger64(args);
                break;
            }
            const char* text = Common::vaArgPtr<const char>(args);
            if (text == nullptr) {
                text = "(null)";
                precision = -1;
            }
            // Without a terminator when the precision ends it.
            size_t size = 0;
            while ((precision < 0 || size < static_cast<size_t>(precision)) && text[size] != '\0') {
                ++size;
            }
            AppendPadded(out, {text, size}, width, left);
            break;
        }
        default:
            LOG_ERROR(Lib_LibcInternal, "Unknown conversion in '{}'", format);
            out.append(format, at);
            if (conversion == '\0') {
                return out;
            }
            out.push_back(conversion);
            break;
        }
        format = at + 1;
    }
    return out;
}

static s32 PS5_SYSV_ABI internal_vsnprintf(char* s, size_t n, const char* format,
                                           Common::VaList* args) {
    const std::string text = Format(format, args);
    if (n != 0) {
        const size_t copied = std::min(text.size(), n - 1);
        std::memcpy(s, text.data(), copied);
        s[copied] = '\0';
    }
    return static_cast<s32>(text.size());
}

static s32 WriteStdout(std::string_view text) {
    return Kernel::sceKernelWrite(1, text.data(), text.size()) < 0 ? -1 : 0;
}

// The functions with variable arguments. VA_ARGS are the registers, then the stack.
static s32 PS5_SYSV_ABI internal_snprintf(VA_ARGS) {
    VA_CTX(ctx);
    ctx.va_list.gp_offset = 3 * sizeof(u64);
    return internal_vsnprintf(reinterpret_cast<char*>(rdi), rsi, reinterpret_cast<const char*>(rdx),
                              &ctx.va_list);
}

static s32 PS5_SYSV_ABI internal_printf(VA_ARGS) {
    VA_CTX(ctx);
    ctx.va_list.gp_offset = sizeof(u64);
    const std::string text = Format(reinterpret_cast<const char*>(rdi), &ctx.va_list);
    return WriteStdout(text) < 0 ? -1 : static_cast<s32>(text.size());
}

static s32 PS5_SYSV_ABI internal_puts(const char* str) {
    return WriteStdout(std::string{str} + '\n');
}

static s32 PS5_SYSV_ABI internal_putchar(s32 c) {
    const char value = static_cast<char>(c);
    return WriteStdout({&value, 1}) < 0 ? -1 : static_cast<u8>(value);
}

void RegisterIo(HleLibraryDefinition& lib) {
    lib.ExportVariadic<&internal_snprintf>("eLdDw6l0-bU");
    lib.ExportVariadic<&internal_printf>("hcuQgD53UxM");
    lib.Export<&internal_vsnprintf>("Q2V+iqvjgC0");
    lib.Export<&internal_puts>("YQ0navp+YIc");
    lib.Export<&internal_putchar>("m5wN+SwZOR4");
}

} // namespace Libraries::LibcInternal
