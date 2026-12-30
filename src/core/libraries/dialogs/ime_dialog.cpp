// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-30  libSceImeDialog, after shadPS4's ime_dialog.cpp. The text is written to the game's
//               buffer, and filtered, on the game's thread, when it asks how the dialog ended.

#include <algorithm>
#include <atomic>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "common/logging/log.h"
#include "core/libraries/dialogs/common_dialog.h"
#include "core/libraries/dialogs/ime_dialog.h"
#include "core/libraries/libs.h"
#include "core/libraries/user_service/user_service.h"

namespace Libraries::ImeDialog {

namespace {

constexpr u32 MAX_TITLE_LENGTH = 128;
constexpr u32 MAX_PLACEHOLDER_LENGTH = 64;

std::mutex g_mutex;
Status g_status = Status::NONE;
EndStatus g_end_status = EndStatus::OK;
Param g_param{};
Dialog g_dialog{};
std::u16string g_result;     // the text the user made
bool g_is_written = false;   // whether it's in the game's buffer
bool g_is_filtering = false; // the game's filter is running, without g_mutex

std::atomic<u64> g_last_id{0};
std::atomic<bool> g_is_window_used{false};

constexpr bool IsHighSurrogate(char32_t c) {
    return c >= 0xD800 && c <= 0xDBFF;
}
constexpr bool IsLowSurrogate(char32_t c) {
    return c >= 0xDC00 && c <= 0xDFFF;
}

// The first max_length units, without half a character at the end.
std::u16string_view Cut(std::u16string_view text, u32 max_length) {
    text = text.substr(0, max_length);
    if (!text.empty() && IsHighSurrogate(text.back())) {
        text.remove_suffix(1);
    }
    return text;
}

std::string ReadText(const char16_t* text, u32 max_length) {
    if (text == nullptr) {
        return {};
    }
    const auto* end = std::find(text, text + max_length, u'\0');
    return ToUtf8(Cut({text, end}, max_length));
}

// g_mutex is held.
void End(EndStatus end_status) {
    g_status = Status::FINISHED;
    g_end_status = end_status;
    CommonDialog::SetOpen(false);
}

// g_mutex is held.
void Close() {
    if (g_status == Status::RUNNING) {
        CommonDialog::SetOpen(false);
    }
    if (g_status != Status::NONE) {
        StopUsingWindow();
    }
    g_status = Status::NONE;
    g_result.clear();
    g_param = {};
}

// Puts the text in the game's buffer, once the dialog has ended and its filter has seen it. A
// dialog that was canceled leaves the buffer as it was. False if the filter still runs.
bool WriteResult(std::unique_lock<std::mutex>& lock) {
    if (g_is_written || g_end_status != EndStatus::OK) {
        return true;
    }
    if (g_is_filtering) {
        return false;
    }
    if (g_param.filter != nullptr) {
        const auto id = g_dialog.id;
        const auto filter = g_param.filter;
        const u32 max_length = g_param.max_text_length;
        const auto text = g_result;
        // It may call this library.
        g_is_filtering = true;
        lock.unlock();
        auto filtered = Filter(filter, text, max_length);
        lock.lock();
        g_is_filtering = false;
        if (g_status != Status::FINISHED || g_dialog.id != id) {
            return true;
        }
        g_result = std::move(filtered);
    }
    const auto text = Cut(g_result, g_param.max_text_length);
    std::ranges::copy(text, g_param.input_text_buffer);
    g_param.input_text_buffer[text.size()] = u'\0';
    g_is_written = true;
    return true;
}

} // namespace

std::string ToUtf8(std::u16string_view text) {
    std::string out;
    for (size_t i = 0; i < text.size(); i++) {
        char32_t c = text[i];
        if (IsHighSurrogate(c) && i + 1 < text.size() && IsLowSurrogate(text[i + 1])) {
            c = 0x10000 + ((c - 0xD800) << 10) + (text[++i] - 0xDC00);
        } else if (IsHighSurrogate(c) || IsLowSurrogate(c)) {
            c = 0xFFFD;
        }
        if (c < 0x80) {
            out += static_cast<char>(c);
        } else if (c < 0x800) {
            out += static_cast<char>(0xC0 | (c >> 6));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else if (c < 0x10000) {
            out += static_cast<char>(0xE0 | (c >> 12));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (c >> 18));
            out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (c & 0x3F));
        }
    }
    return out;
}

std::u16string ToUtf16(std::string_view text) {
    std::u16string out;
    for (size_t i = 0; i < text.size();) {
        const auto first = static_cast<u8>(text[i++]);
        if (first < 0x80) {
            out += static_cast<char16_t>(first);
            continue;
        }
        const u32 num_more = first >= 0xF0 ? 3 : first >= 0xE0 ? 2 : first >= 0xC0 ? 1 : 0;
        if (num_more == 0 || i + num_more > text.size()) {
            continue;
        }
        char32_t c = first & (0x3F >> num_more);
        for (u32 n = 0; n < num_more; n++) {
            c = (c << 6) | (static_cast<u8>(text[i++]) & 0x3F);
        }
        if (c < 0x10000) {
            out += static_cast<char16_t>(c);
        } else {
            out += static_cast<char16_t>(0xD800 + ((c - 0x10000) >> 10));
            out += static_cast<char16_t>(0xDC00 + (c & 0x3FF));
        }
    }
    return out;
}

u64 NextDialogId() {
    return ++g_last_id;
}

bool UseWindow() {
    return !g_is_window_used.exchange(true);
}

void StopUsingWindow() {
    g_is_window_used = false;
}

std::u16string Filter(TextFilter filter, const std::u16string& text, u32 max_length) {
    std::vector<char16_t> filtered(MAX_TEXT_LENGTH + 1);
    u32 length = max_length;
    if (filter(filtered.data(), &length, text.c_str(), static_cast<u32>(text.size())) != 0 ||
        length > max_length) {
        return text;
    }
    return {filtered.begin(), std::find(filtered.begin(), filtered.begin() + length, u'\0')};
}

Error PS5_SYSV_ABI sceImeDialogInit(const Param* param, const void* extended) {
    std::scoped_lock lock{g_mutex};
    if (g_status != Status::NONE || g_is_filtering) {
        LOG_ERROR(Lib_CommonDlg, "status = {}", static_cast<u32>(g_status));
        return Error::BUSY;
    }
    if (param == nullptr) {
        return Error::INVALID_ADDRESS;
    }
    // Not the texts, which may be the player's.
    LOG_INFO(Lib_CommonDlg,
             "user_id = {:#x}, type = {}, option = {:#x}, max_text_length = {}, filter = {}, "
             "extended = {}",
             param->user_id, static_cast<u32>(param->type), param->option, param->max_text_length,
             param->filter != nullptr, extended != nullptr);
    if (param->type > Type::NUMBER) {
        return Error::INVALID_TYPE;
    }
    if (!UserService::IsValidUserId(param->user_id) &&
        param->user_id != UserService::PROSPERO_USER_SERVICE_USER_ID_EVERYONE) {
        LOG_ERROR(Lib_CommonDlg, "user_id = {:#x}", param->user_id);
        return Error::INVALID_USER_ID;
    }
    if (param->max_text_length == 0 || param->max_text_length > MAX_TEXT_LENGTH) {
        LOG_ERROR(Lib_CommonDlg, "max_text_length = {}", param->max_text_length);
        return Error::INVALID_MAX_TEXT_LENGTH;
    }
    if (param->input_text_buffer == nullptr) {
        return Error::INVALID_INPUT_TEXT_BUFFER;
    }
    const bool is_multiline = (param->option & OPTION_MULTILINE) != 0;
    const bool is_password = (param->option & OPTION_PASSWORD) != 0;
    if (is_multiline && is_password) {
        return Error::INVALID_PARAM;
    }

    if (!UseWindow()) {
        LOG_ERROR(Lib_CommonDlg, "libSceIme's keyboard is open");
        return Error::NOT_ACTIVE;
    }

    g_param = *param;
    g_result.clear();
    g_is_written = false;
    g_dialog = {
        .id = NextDialogId(),
        .type = param->type,
        .enter_label = param->enter_label,
        .is_multiline = is_multiline,
        .is_password = is_password,
        .is_capitalized = param->type == Type::DEFAULT && !is_password &&
                          (param->option & OPTION_NO_AUTO_CAPITALIZATION) == 0,
        .max_length = param->max_text_length,
        .title = ReadText(param->title, MAX_TITLE_LENGTH),
        .placeholder = ReadText(param->placeholder, MAX_PLACEHOLDER_LENGTH),
        .text = ReadText(param->input_text_buffer, param->max_text_length),
    };
    g_status = Status::RUNNING;
    CommonDialog::SetOpen(true);
    return Error::OK;
}

Status PS5_SYSV_ABI sceImeDialogGetStatus() {
    std::unique_lock lock{g_mutex};
    if (g_status == Status::FINISHED && !WriteResult(lock)) {
        return Status::RUNNING;
    }
    return g_status;
}

Error PS5_SYSV_ABI sceImeDialogGetResult(DialogResult* result) {
    std::unique_lock lock{g_mutex};
    if (g_status == Status::NONE) {
        return Error::DIALOG_NOT_IN_USE;
    }
    if (result == nullptr) {
        return Error::INVALID_ADDRESS;
    }
    if (g_status != Status::FINISHED || !WriteResult(lock)) {
        return Error::DIALOG_NOT_FINISHED;
    }
    result->end_status = g_end_status;
    LOG_INFO(Lib_CommonDlg, "end_status = {}", static_cast<u32>(g_end_status));
    return Error::OK;
}

Error PS5_SYSV_ABI sceImeDialogAbort() {
    LOG_INFO(Lib_CommonDlg, "called");
    std::scoped_lock lock{g_mutex};
    if (g_status == Status::NONE) {
        return Error::DIALOG_NOT_IN_USE;
    }
    if (g_status != Status::RUNNING) {
        return Error::DIALOG_NOT_RUNNING;
    }
    End(EndStatus::ABORTED);
    return Error::OK;
}

Error PS5_SYSV_ABI sceImeDialogForceClose() {
    LOG_INFO(Lib_CommonDlg, "called");
    std::scoped_lock lock{g_mutex};
    if (g_status == Status::NONE) {
        return Error::DIALOG_NOT_IN_USE;
    }
    Close();
    return Error::OK;
}

Error PS5_SYSV_ABI sceImeDialogTerm() {
    LOG_DEBUG(Lib_CommonDlg, "called");
    std::unique_lock lock{g_mutex};
    if (g_status == Status::NONE) {
        return Error::DIALOG_NOT_IN_USE;
    }
    if (g_status != Status::FINISHED || !WriteResult(lock)) {
        return Error::DIALOG_NOT_FINISHED;
    }
    Close();
    return Error::OK;
}

Error PS5_SYSV_ABI sceImeDialogGetPanelSize(const Param* param, u32* width, u32* height) {
    if (param == nullptr || width == nullptr || height == nullptr) {
        return Error::INVALID_ADDRESS;
    }
    if (param->type > Type::NUMBER) {
        return Error::INVALID_TYPE;
    }
    // The console's panel, for the game's layout; the window here has a size of its own.
    const bool is_number = param->type == Type::NUMBER;
    const bool is_multiline = (param->option & OPTION_MULTILINE) != 0;
    const u32 scale = (param->option & OPTION_USE_OVER_2K_COORDINATES) != 0 ? 2 : 1;
    *width = (is_number ? 370 : 793) * scale;
    *height = (is_number ? 522 : is_multiline ? 628 : 528) * scale;
    return Error::OK;
}

Error PS5_SYSV_ABI sceImeDialogGetPanelSizeExtended(const Param* param, const void* /*extended*/,
                                                    u32* width, u32* height) {
    return sceImeDialogGetPanelSize(param, width, height);
}

Error PS5_SYSV_ABI sceImeDialogGetPanelPositionAndForm(PositionAndForm* form) {
    std::scoped_lock lock{g_mutex};
    if (g_status == Status::NONE) {
        return Error::DIALOG_NOT_IN_USE;
    }
    if (form == nullptr) {
        return Error::INVALID_ADDRESS;
    }
    *form = {
        .type = PANEL_TYPE_DIALOG,
        .posx = g_param.posx,
        .posy = g_param.posy,
        .horizontal_alignment = g_param.horizontal_alignment,
        .vertical_alignment = g_param.vertical_alignment,
        .width = 0,
        .height = 0,
    };
    return sceImeDialogGetPanelSize(&g_param, &form->width, &form->height);
}

std::optional<Dialog> GetOpenDialog() {
    std::scoped_lock lock{g_mutex};
    return g_status == Status::RUNNING ? std::optional{g_dialog} : std::nullopt;
}

bool IsDialogOpen() {
    std::scoped_lock lock{g_mutex};
    return g_status == Status::RUNNING;
}

void Finish(u64 id, const std::string& text) {
    std::scoped_lock lock{g_mutex};
    if (g_status == Status::RUNNING && g_dialog.id == id) {
        g_result = ToUtf16(text);
        End(EndStatus::OK);
    }
}

void Cancel(u64 id) {
    std::scoped_lock lock{g_mutex};
    if (g_status == Status::RUNNING && g_dialog.id == id) {
        End(EndStatus::USER_CANCELED);
    }
}

void Reset() {
    std::scoped_lock lock{g_mutex};
    Close();
    // The game that ended may have been in its filter.
    g_is_filtering = false;
}

void RegisterLib(HleModuleDefinition& module) {
    // TODO: sceImeDialogInitInternal and the others that only the system uses.
    auto& lib = module.AddLibrary("libSceImeDialog", 1, "libSceImeDialog");
    lib.Export<&sceImeDialogInit>("NUeBrN7hzf0");
    lib.Export<&sceImeDialogGetStatus>("IADmD4tScBY");
    lib.Export<&sceImeDialogGetResult>("x01jxu+vxlc");
    lib.Export<&sceImeDialogAbort>("oBmw4xrmfKs");
    lib.Export<&sceImeDialogForceClose>("bX4H+sxPI-o");
    lib.Export<&sceImeDialogTerm>("gyTyVn+bXMw");
    lib.Export<&sceImeDialogGetPanelSize>("wqsJvRXwl58");
    lib.Export<&sceImeDialogGetPanelSizeExtended>("CRD+jSErEJQ");
    lib.Export<&sceImeDialogGetPanelPositionAndForm>("8jqzzPioYl8");
}

} // namespace Libraries::ImeDialog
