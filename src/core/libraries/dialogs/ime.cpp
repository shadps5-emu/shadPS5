// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-30  libSceIme, after shadPS4's ime.cpp, less its events for input methods, which the
//               computer has its own of. The window only leaves what the text is now, and
//               sceImeUpdate tells the game how it differs from what the game has.

#include <algorithm>
#include <cmath>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>

#include "common/logging/log.h"
#include "common/scope_exit.h"
#include "core/libraries/dialogs/common_dialog.h"
#include "core/libraries/dialogs/ime.h"
#include "core/libraries/libs.h"
#include "core/libraries/user_service/user_service.h"

namespace Libraries::Ime {

using ImeDialog::Dialog;
using ImeDialog::EnterLabel;
using ImeDialog::Type;

namespace {

constexpr u32 PANEL_TYPE_OSK = 1;

struct Input {
    bool is_open = false;
    Param param{};
    Dialog dialog{};
    // What the game has, and what the window has.
    std::u16string game_text;
    u32 game_caret = 0;
    std::u16string text;
    u32 caret = 0;

    bool sends_open = false;
    bool sends_enter = false;
    bool sends_close = false;
    bool is_updating = false;
    bool is_moving_caret = false; // the handler is told of a move
    bool has_set_caret = false;   // and answered with sceImeSetCaret
};

struct Keyboard {
    bool is_open = false;
    s32 user_id = 0;
    KeyboardParam param{};
    bool sends_open = false;
};

std::mutex g_mutex;
Input g_input;
Keyboard g_keyboard;

bool IsAllowedUser(s32 user_id) {
    return UserService::IsValidUserId(user_id) ||
           user_id == UserService::PROSPERO_USER_SERVICE_USER_ID_EVERYONE;
}

float GetScale(const Param& param) {
    return (param.option & ImeDialog::OPTION_USE_OVER_2K_COORDINATES) != 0 ? 2.0f : 1.0f;
}

// g_mutex is held, but not while the handler runs, which may call this library. False if the
// input isn't open anymore after it.
bool Send(std::unique_lock<std::mutex>& lock, const Event& event) {
    const auto handler = g_input.param.handler;
    void* const arg = g_input.param.arg;
    const u64 id = g_input.dialog.id;
    lock.unlock();
    handler(arg, &event);
    lock.lock();
    return g_input.is_open && g_input.dialog.id == id;
}

// g_mutex is held.
Event MakeTextEvent(u32 index, s32 length) {
    auto* buffer = g_input.param.input_text_buffer;
    std::ranges::copy(g_input.game_text, buffer);
    buffer[g_input.game_text.size()] = u'\0';
    Event event{.id = EventId::UPDATE_TEXT, .param = {.reserved = {}}};
    event.param.text = {
        .str = buffer,
        .caret_index = g_input.game_caret,
        .area_num = 1,
        .text_area = {{.mode = TEXT_AREA_MODE_EDIT, .index = index, .length = length}},
    };
    return event;
}

// g_mutex is held. The window takes the game's text and caret.
void SetWindowText() {
    g_input.text = g_input.game_text;
    g_input.caret = g_input.game_caret;
    g_input.dialog.text_revision++;
}

void SetWindowCaret() {
    g_input.caret = g_input.game_caret;
    g_input.dialog.caret_revision++;
}

bool SendText(std::unique_lock<std::mutex>& lock) {
    if (g_input.text == g_input.game_text) {
        return true;
    }
    auto text = g_input.text;
    u32 caret = g_input.caret;
    if (g_input.param.filter != nullptr && text.size() > g_input.game_text.size()) {
        const u64 id = g_input.dialog.id;
        const auto filter = g_input.param.filter;
        const u32 max_length = g_input.param.max_text_length;
        lock.unlock();
        auto filtered = ImeDialog::Filter(filter, text, max_length);
        lock.lock();
        if (!g_input.is_open || g_input.dialog.id != id) {
            return false;
        }
        if (filtered != text) {
            // After what was after the caret, or at the end.
            const size_t after = text.size() - std::min<size_t>(caret, text.size());
            caret = static_cast<u32>(filtered.size() - std::min(after, filtered.size()));
            text = std::move(filtered);
            g_input.text = text;
            g_input.caret = caret;
            g_input.dialog.text_revision++;
        }
        if (text == g_input.game_text) {
            return true;
        }
    }
    const auto& old = g_input.game_text;
    const auto first = std::ranges::mismatch(old, text).in1 - old.begin();
    const s32 length = static_cast<s32>(text.size()) - static_cast<s32>(old.size());
    g_input.game_text = std::move(text);
    g_input.game_caret = std::min(caret, static_cast<u32>(g_input.game_text.size()));
    return Send(lock, MakeTextEvent(static_cast<u32>(first), length));
}

// One character at a time, which the game answers with sceImeSetCaret.
bool SendCaret(std::unique_lock<std::mutex>& lock) {
    while (g_input.caret != g_input.game_caret && g_input.text == g_input.game_text) {
        const bool is_left = g_input.caret < g_input.game_caret;
        const u32 expected = is_left ? g_input.game_caret - 1 : g_input.game_caret + 1;
        Event event{.id = EventId::UPDATE_CARET, .param = {.reserved = {}}};
        event.param.caret_move = is_left ? CaretMove::LEFT : CaretMove::RIGHT;
        g_input.is_moving_caret = true;
        g_input.has_set_caret = false;
        const bool is_open = Send(lock, event);
        g_input.is_moving_caret = false;
        if (!is_open) {
            return false;
        }
        if (!g_input.has_set_caret) {
            g_input.game_caret = std::min(expected, static_cast<u32>(g_input.game_text.size()));
        } else if (g_input.game_caret != expected) {
            // The game has it elsewhere.
            SetWindowCaret();
        }
    }
    return true;
}

// g_mutex is held.
void SendKeyboardOpen(std::unique_lock<std::mutex>& lock) {
    if (!std::exchange(g_keyboard.sends_open, false)) {
        return;
    }
    Event event{.id = EventId::KEYBOARD_OPEN, .param = {.reserved = {}}};
    event.param.resource_ids.user_id = g_keyboard.user_id;
    const auto param = g_keyboard.param;
    lock.unlock();
    param.handler(param.arg, &event);
    lock.lock();
}

// g_mutex is held.
void Close() {
    if (g_input.is_open) {
        CommonDialog::SetOpen(false);
        ImeDialog::StopUsingWindow();
    }
    g_input = {};
}

} // namespace

void PS5_SYSV_ABI sceImeParamInit(Param* param) {
    if (param != nullptr) {
        *param = {};
        param->user_id = UserService::PROSPERO_USER_SERVICE_USER_ID_INVALID;
    }
}

Error PS5_SYSV_ABI sceImeOpen(const Param* param, const void* extended) {
    std::scoped_lock lock{g_mutex};
    if (g_input.is_open) {
        LOG_ERROR(Lib_CommonDlg, "it's open already");
        return Error::BUSY;
    }
    if (param == nullptr) {
        return Error::INVALID_ADDRESS;
    }
    // Not the text, which may be the player's.
    LOG_INFO(Lib_CommonDlg,
             "user_id = {:#x}, type = {}, option = {:#x}, max_text_length = {}, filter = {}, "
             "position = {}, {}, extended = {}",
             param->user_id, static_cast<u32>(param->type), param->option, param->max_text_length,
             param->filter != nullptr, param->posx, param->posy, extended != nullptr);
    if (!IsAllowedUser(param->user_id)) {
        LOG_ERROR(Lib_CommonDlg, "user_id = {:#x}", param->user_id);
        return Error::INVALID_USER_ID;
    }
    if (param->type > Type::NUMBER) {
        return Error::INVALID_TYPE;
    }
    if (param->enter_label > EnterLabel::GO) {
        return Error::INVALID_ENTER_LABEL;
    }
    const bool is_multiline = (param->option & ImeDialog::OPTION_MULTILINE) != 0;
    const bool is_password = (param->option & ImeDialog::OPTION_PASSWORD) != 0;
    if (is_multiline && is_password) {
        return Error::INVALID_PARAM;
    }
    if (param->max_text_length == 0 || param->max_text_length > ImeDialog::MAX_TEXT_LENGTH) {
        return Error::INVALID_MAX_TEXT_LENGTH;
    }
    if (param->input_text_buffer == nullptr) {
        return Error::INVALID_INPUT_TEXT_BUFFER;
    }
    const float width = 1920.0f * GetScale(*param);
    const float height = 1080.0f * GetScale(*param);
    if (!(param->posx >= 0.0f && param->posx < width)) {
        return Error::INVALID_POSX;
    }
    if (!(param->posy >= 0.0f && param->posy < height)) {
        return Error::INVALID_POSY;
    }
    if (param->horizontal_alignment > 2) {
        return Error::INVALID_HORIZONTAL_ALIGNMENT;
    }
    if (param->vertical_alignment > 2) {
        return Error::INVALID_VERTICAL_ALIGNMENT;
    }
    if (param->handler == nullptr) {
        return Error::INVALID_HANDLER;
    }
    if (!ImeDialog::UseWindow()) {
        LOG_ERROR(Lib_CommonDlg, "libSceImeDialog's dialog is open");
        return Error::NOT_ACTIVE;
    }

    const auto* text = param->input_text_buffer;
    g_input = {};
    g_input.is_open = true;
    g_input.param = *param;
    g_input.game_text = {text, std::find(text, text + param->max_text_length, u'\0')};
    g_input.game_caret = static_cast<u32>(g_input.game_text.size());
    g_input.text = g_input.game_text;
    g_input.caret = g_input.game_caret;
    g_input.sends_open = true;
    g_input.dialog = {
        .id = ImeDialog::NextDialogId(),
        .type = param->type,
        .enter_label = param->enter_label,
        .is_multiline = is_multiline,
        .is_password = is_password,
        .is_capitalized = param->type == Type::DEFAULT && !is_password &&
                          (param->option & ImeDialog::OPTION_NO_AUTO_CAPITALIZATION) == 0,
        .max_length = param->max_text_length,
        .title = {},
        .placeholder = {},
        .text = {},
        .is_live = true,
        .x = param->posx / width,
        .y = param->posy / height,
        .pivot_x = static_cast<float>(param->horizontal_alignment) / 2.0f,
        .pivot_y = static_cast<float>(param->vertical_alignment) / 2.0f,
    };
    CommonDialog::SetOpen(true);
    return Error::OK;
}

Error PS5_SYSV_ABI sceImeUpdate(EventHandler handler) {
    std::unique_lock lock{g_mutex};
    const bool is_input = g_input.is_open && g_input.param.handler == handler;
    const bool is_keyboard = g_keyboard.is_open && g_keyboard.param.handler == handler;
    if (!is_input && !is_keyboard) {
        return Error::NOT_OPENED;
    }
    if (is_keyboard) {
        SendKeyboardOpen(lock);
    }
    if (!is_input || !g_input.is_open || g_input.is_updating) {
        return Error::OK;
    }
    const u64 id = g_input.dialog.id;
    g_input.is_updating = true;
    SCOPE_EXIT {
        if (g_input.dialog.id == id) {
            g_input.is_updating = false;
        }
    };

    if (std::exchange(g_input.sends_open, false)) {
        Event event{.id = EventId::OPEN, .param = {.reserved = {}}};
        auto& rect = event.param.rect;
        rect.x = g_input.param.posx;
        rect.y = g_input.param.posy;
        sceImeGetPanelSize(&g_input.param, &rect.width, &rect.height);
        if (!Send(lock, event)) {
            return Error::OK;
        }
    }
    // What was typed before enter is told before it.
    const bool sends_enter = std::exchange(g_input.sends_enter, false);
    const bool sends_close = std::exchange(g_input.sends_close, false);
    if (!SendText(lock) || !SendCaret(lock)) {
        return Error::OK;
    }
    if (sends_enter && !Send(lock, {.id = EventId::PRESS_ENTER, .param = {.reserved = {}}})) {
        return Error::OK;
    }
    if (sends_close) {
        Send(lock, {.id = EventId::PRESS_CLOSE, .param = {.reserved = {}}});
    }
    return Error::OK;
}

Error PS5_SYSV_ABI sceImeClose() {
    LOG_INFO(Lib_CommonDlg, "called");
    std::scoped_lock lock{g_mutex};
    if (!g_input.is_open) {
        return Error::NOT_OPENED;
    }
    Close();
    return Error::OK;
}

Error PS5_SYSV_ABI sceImeSetText(const char16_t* text, u32 length) {
    std::scoped_lock lock{g_mutex};
    if (!g_input.is_open) {
        return Error::NOT_OPENED;
    }
    if (text == nullptr) {
        return Error::INVALID_ADDRESS;
    }
    length = std::min(length, g_input.param.max_text_length);
    std::u16string new_text{text, std::find(text, text + length, u'\0')};
    if (new_text == g_input.game_text && new_text != g_input.text) {
        // The text the game was just told of, and the user typed on.
        return Error::OK;
    }
    const auto end = static_cast<u32>(new_text.size());
    if (new_text != g_input.text) {
        g_input.game_text = std::move(new_text);
        g_input.game_caret = end;
        SetWindowText();
    } else if (g_input.caret != end || g_input.game_caret != end) {
        g_input.game_text = std::move(new_text);
        g_input.game_caret = end;
        SetWindowCaret();
    }
    auto* buffer = g_input.param.input_text_buffer;
    std::ranges::copy(g_input.game_text, buffer);
    buffer[g_input.game_text.size()] = u'\0';
    return Error::OK;
}

Error PS5_SYSV_ABI sceImeSetCaret(const Caret* caret) {
    std::unique_lock lock{g_mutex};
    if (!g_input.is_open) {
        return Error::NOT_OPENED;
    }
    if (caret == nullptr) {
        return Error::INVALID_ADDRESS;
    }
    if (!std::isfinite(caret->x) || !std::isfinite(caret->y) ||
        caret->index > g_input.game_text.size()) {
        return Error::INVALID_PARAM;
    }
    g_input.has_set_caret = true;
    // Games call this each frame, as it's also where the caret is on the screen.
    if (caret->index == g_input.game_caret) {
        return Error::OK;
    }
    g_input.game_caret = caret->index;
    if (!g_input.is_moving_caret && g_input.text == g_input.game_text) {
        SetWindowCaret();
    }
    Send(lock, MakeTextEvent(0, 0));
    return Error::OK;
}

Error PS5_SYSV_ABI sceImeSetTextGeometry(u32 /*mode*/, const Rect* geometry) {
    std::scoped_lock lock{g_mutex};
    if (!g_input.is_open) {
        return Error::NOT_OPENED;
    }
    return geometry == nullptr ? Error::INVALID_ADDRESS : Error::OK;
}

// There are never candidates.
Error PS5_SYSV_ABI sceImeSetCandidateIndex(s32 /*index*/) {
    std::scoped_lock lock{g_mutex};
    return g_input.is_open ? Error::INVALID_TIMING : Error::NOT_OPENED;
}

Error PS5_SYSV_ABI sceImeConfirmCandidate(s32 index) {
    return sceImeSetCandidateIndex(index);
}

Error PS5_SYSV_ABI sceImeGetPanelSize(const Param* param, u32* width, u32* height) {
    if (param == nullptr || width == nullptr || height == nullptr) {
        return Error::INVALID_ADDRESS;
    }
    if (param->type > Type::NUMBER) {
        return Error::INVALID_TYPE;
    }
    // The console's panel, for the game's layout; the window here has a size of its own.
    const u32 scale = (param->option & ImeDialog::OPTION_USE_OVER_2K_COORDINATES) != 0 ? 2 : 1;
    *width = (param->type == Type::NUMBER ? 370 : 793) * scale;
    *height = (param->type == Type::NUMBER ? 402 : 408) * scale;
    return Error::OK;
}

Error PS5_SYSV_ABI sceImeGetPanelPositionAndForm(ImeDialog::PositionAndForm* form) {
    std::scoped_lock lock{g_mutex};
    if (!g_input.is_open) {
        return Error::NOT_OPENED;
    }
    if (form == nullptr) {
        return Error::INVALID_ADDRESS;
    }
    *form = {
        .type = PANEL_TYPE_OSK,
        .posx = g_input.param.posx,
        .posy = g_input.param.posy,
        .horizontal_alignment = g_input.param.horizontal_alignment,
        .vertical_alignment = g_input.param.vertical_alignment,
        .width = 0,
        .height = 0,
    };
    return sceImeGetPanelSize(&g_input.param, &form->width, &form->height);
}

Error PS5_SYSV_ABI sceImeKeyboardOpen(s32 user_id, const KeyboardParam* param) {
    LOG_INFO(Lib_CommonDlg, "user_id = {:#x}: no keyboard is connected", user_id);
    std::scoped_lock lock{g_mutex};
    if (param == nullptr) {
        return Error::INVALID_ADDRESS;
    }
    if (param->handler == nullptr) {
        return Error::INVALID_HANDLER;
    }
    if (g_keyboard.is_open) {
        return Error::BUSY;
    }
    if (!IsAllowedUser(user_id)) {
        return Error::INVALID_USER_ID;
    }
    g_keyboard = {.is_open = true, .user_id = user_id, .param = *param, .sends_open = true};
    return Error::OK;
}

Error PS5_SYSV_ABI sceImeKeyboardUpdate(EventHandler handler) {
    std::unique_lock lock{g_mutex};
    if (!g_keyboard.is_open || g_keyboard.param.handler != handler) {
        return Error::NOT_OPENED;
    }
    SendKeyboardOpen(lock);
    return Error::OK;
}

Error PS5_SYSV_ABI sceImeKeyboardClose(s32 user_id) {
    std::scoped_lock lock{g_mutex};
    if (!g_keyboard.is_open) {
        return Error::NOT_OPENED;
    }
    if (g_keyboard.user_id != user_id) {
        return Error::INVALID_USER_ID;
    }
    g_keyboard = {};
    return Error::OK;
}

Error PS5_SYSV_ABI sceImeKeyboardGetResourceId(s32 user_id, ResourceIds* ids) {
    std::scoped_lock lock{g_mutex};
    if (!g_keyboard.is_open) {
        return Error::NOT_OPENED;
    }
    if (ids == nullptr) {
        return Error::INVALID_ADDRESS;
    }
    *ids = {.user_id = user_id, .resource_id = {}};
    return Error::OK;
}

Error PS5_SYSV_ABI sceImeKeyboardGetInfo(u32 /*resource_id*/, void* info) {
    std::scoped_lock lock{g_mutex};
    if (!g_keyboard.is_open) {
        return Error::NOT_OPENED;
    }
    return info == nullptr ? Error::INVALID_ADDRESS : Error::NO_RESOURCE_ID;
}

Error PS5_SYSV_ABI sceImeKeyboardSetMode(s32 /*user_id*/, u32 /*mode*/) {
    std::scoped_lock lock{g_mutex};
    return g_keyboard.is_open ? Error::OK : Error::NOT_OPENED;
}

std::optional<Dialog> GetOpenDialog() {
    std::scoped_lock lock{g_mutex};
    if (!g_input.is_open) {
        return std::nullopt;
    }
    auto dialog = g_input.dialog;
    dialog.text = ImeDialog::ToUtf8(g_input.text);
    dialog.caret = g_input.caret;
    return dialog;
}

bool IsOpen() {
    std::scoped_lock lock{g_mutex};
    return g_input.is_open;
}

void Edit(const Dialog& seen, const std::string& text, u32 caret) {
    std::scoped_lock lock{g_mutex};
    const auto& now = g_input.dialog;
    // What the game set since then wins.
    if (!g_input.is_open || now.id != seen.id || now.text_revision != seen.text_revision) {
        return;
    }
    g_input.text = ImeDialog::ToUtf16(text);
    if (now.caret_revision == seen.caret_revision) {
        g_input.caret = caret;
    }
    g_input.caret = std::min(g_input.caret, static_cast<u32>(g_input.text.size()));
}

void Press(u64 id, bool is_enter) {
    std::scoped_lock lock{g_mutex};
    if (g_input.is_open && g_input.dialog.id == id) {
        (is_enter ? g_input.sends_enter : g_input.sends_close) = true;
    }
}

void Reset() {
    std::scoped_lock lock{g_mutex};
    Close();
    g_keyboard = {};
}

void RegisterLib(HleModuleDefinition& module) {
    // TODO: the keyboard's keys, sceImeDisableController, and the others that only the system uses.
    auto& lib = module.AddLibrary("libSceIme", 1, "libSceIme");
    lib.Export<&sceImeParamInit>("WmYDzdC4EHI");
    lib.Export<&sceImeOpen>("RPydv-Jr1bc");
    lib.Export<&sceImeUpdate>("-4GCfYdNF1s");
    lib.Export<&sceImeClose>("TmVP8LzcFcY");
    lib.Export<&sceImeSetText>("ieCNrVrzKd4");
    lib.Export<&sceImeSetCaret>("WLxUN2WMim8");
    lib.Export<&sceImeSetTextGeometry>("TXYHFRuL8UY");
    lib.Export<&sceImeSetCandidateIndex>("TQaogSaqkEk");
    lib.Export<&sceImeConfirmCandidate>("tKLmVIUkpyM");
    lib.Export<&sceImeGetPanelSize>("ziPDcIjO0Vk");
    lib.Export<&sceImeGetPanelPositionAndForm>("T6FYjZXG93o");
    lib.Export<&sceImeKeyboardOpen>("eaFXjfJv3xs");
    lib.Export<&sceImeKeyboardUpdate>("3Hx2Uw9xnv8");
    lib.Export<&sceImeKeyboardClose>("PMVehSlfZ94");
    lib.Export<&sceImeKeyboardGetResourceId>("dKadqZFgKKQ");
    lib.Export<&sceImeKeyboardGetInfo>("VkqLPArfFdc");
    lib.Export<&sceImeKeyboardSetMode>("ua+13Hk9kKs");
}

} // namespace Libraries::Ime
