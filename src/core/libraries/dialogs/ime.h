// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-30  libSceIme, with the types of shadPS4's ime_common.h: the keyboard for games that
//               draw the text themselves. The window is libSceImeDialog's.

#pragma once

#include <optional>
#include <string>

#include "common/types.h"
#include "core/libraries/dialogs/ime_dialog.h"

namespace Libraries::Ime {

enum class Error : u32 {
    OK = 0,
    BUSY = 0x80BC0001,
    NOT_OPENED = 0x80BC0002,
    NOT_ACTIVE = 0x80BC0008,
    INVALID_USER_ID = 0x80BC0010,
    INVALID_TYPE = 0x80BC0011,
    INVALID_ENTER_LABEL = 0x80BC0013,
    INVALID_MAX_TEXT_LENGTH = 0x80BC0016,
    INVALID_INPUT_TEXT_BUFFER = 0x80BC0017,
    INVALID_POSX = 0x80BC0018,
    INVALID_POSY = 0x80BC0019,
    INVALID_HORIZONTAL_ALIGNMENT = 0x80BC001A,
    INVALID_VERTICAL_ALIGNMENT = 0x80BC001B,
    INVALID_HANDLER = 0x80BC0022,
    NO_RESOURCE_ID = 0x80BC0023,
    INVALID_PARAM = 0x80BC0030,
    INVALID_ADDRESS = 0x80BC0031,
    INVALID_TIMING = 0x80BC0033,
};

enum class EventId : u32 {
    OPEN = 0,
    UPDATE_TEXT = 1,
    UPDATE_CARET = 2,
    PRESS_CLOSE = 4,
    PRESS_ENTER = 5,
    KEYBOARD_OPEN = 256,
};

enum class CaretMove : u32 {
    LEFT = 1,
    RIGHT = 2,
};

constexpr u32 TEXT_AREA_MODE_EDIT = 1;

struct Rect {
    float x;
    float y;
    u32 width;
    u32 height;
};

struct TextArea {
    u32 mode;
    u32 index;  // where the text changed
    s32 length; // how much longer it became there
};

struct EditText {
    char16_t* str;
    u32 caret_index;
    u32 area_num;
    TextArea text_area[4];
};

struct ResourceIds {
    s32 user_id;
    u32 resource_id[5];
};

union EventParam {
    Rect rect;
    EditText text;
    CaretMove caret_move;
    ResourceIds resource_ids;
    s8 reserved[64];
};

struct Event {
    EventId id;
    EventParam param;
};
static_assert(sizeof(Event) == 0x48);

using EventHandler = void PS5_SYSV_ABI (*)(void* arg, const Event* event);

struct Param {
    s32 user_id;
    ImeDialog::Type type;
    u64 supported_languages;
    ImeDialog::EnterLabel enter_label;
    u32 input_method;
    ImeDialog::TextFilter filter;
    u32 option;
    u32 max_text_length;
    char16_t* input_text_buffer;
    float posx;
    float posy;
    u32 horizontal_alignment;
    u32 vertical_alignment;
    void* work;
    void* arg;
    EventHandler handler;
    s8 reserved[8];
};
static_assert(sizeof(Param) == 0x60);

struct Caret {
    float x;
    float y;
    u32 height;
    u32 index;
};

struct KeyboardParam {
    u32 option;
    s8 reserved1[4];
    void* arg;
    EventHandler handler;
    s8 reserved2[8];
};
static_assert(sizeof(KeyboardParam) == 0x20);

void PS5_SYSV_ABI sceImeParamInit(Param* param);
// extended is the panel's colors and the like, which the window doesn't have.
Error PS5_SYSV_ABI sceImeOpen(const Param* param, const void* extended);
// Tells the handler what happened since the last time.
Error PS5_SYSV_ABI sceImeUpdate(EventHandler handler);
Error PS5_SYSV_ABI sceImeClose();
Error PS5_SYSV_ABI sceImeSetText(const char16_t* text, u32 length);
Error PS5_SYSV_ABI sceImeSetCaret(const Caret* caret);
Error PS5_SYSV_ABI sceImeSetTextGeometry(u32 mode, const Rect* geometry);
Error PS5_SYSV_ABI sceImeSetCandidateIndex(s32 index);
Error PS5_SYSV_ABI sceImeConfirmCandidate(s32 index);
Error PS5_SYSV_ABI sceImeGetPanelSize(const Param* param, u32* width, u32* height);
Error PS5_SYSV_ABI sceImeGetPanelPositionAndForm(ImeDialog::PositionAndForm* form);

// A console's USB keyboard. There's never one: the computer's plays the pad.
Error PS5_SYSV_ABI sceImeKeyboardOpen(s32 user_id, const KeyboardParam* param);
Error PS5_SYSV_ABI sceImeKeyboardUpdate(EventHandler handler);
Error PS5_SYSV_ABI sceImeKeyboardClose(s32 user_id);
Error PS5_SYSV_ABI sceImeKeyboardGetResourceId(s32 user_id, ResourceIds* ids);
Error PS5_SYSV_ABI sceImeKeyboardGetInfo(u32 resource_id, void* info);
Error PS5_SYSV_ABI sceImeKeyboardSetMode(s32 user_id, u32 mode);

/// For the window: the open text, what became of it, with the revisions the window has of the
/// game's changes, and that the user pressed enter, or closed it.
std::optional<ImeDialog::Dialog> GetOpenDialog();
bool IsOpen();
void Edit(const ImeDialog::Dialog& seen, const std::string& text, u32 caret);
void Press(u64 id, bool is_enter);

/// Closes the last game's.
void Reset();

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::Ime
