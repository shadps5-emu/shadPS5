// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-30  libSceImeDialog, with the types of shadPS4's ime_common.h. The dialog is kept here
//               and its window, which the overlay draws, asks for it, as the error dialog's.
//   2026-12-30  What it shares with libSceIme, whose text the same window edits.

#pragma once

#include <optional>
#include <string>
#include <string_view>

#include "common/types.h"

namespace Libraries {
struct HleModuleDefinition;
}

namespace Libraries::ImeDialog {

enum class Error : u32 {
    OK = 0,
    BUSY = 0x80BC0001,
    NOT_ACTIVE = 0x80BC0008,
    INVALID_USER_ID = 0x80BC0010,
    INVALID_TYPE = 0x80BC0011,
    INVALID_MAX_TEXT_LENGTH = 0x80BC0016,
    INVALID_INPUT_TEXT_BUFFER = 0x80BC0017,
    INVALID_PARAM = 0x80BC0030,
    INVALID_ADDRESS = 0x80BC0031,
    DIALOG_NOT_RUNNING = 0x80BC0105,
    DIALOG_NOT_FINISHED = 0x80BC0106,
    DIALOG_NOT_IN_USE = 0x80BC0107,
};

enum class Status : u32 {
    NONE = 0,
    RUNNING = 1,
    FINISHED = 2,
};

enum class EndStatus : u32 {
    OK = 0,
    USER_CANCELED = 1,
    ABORTED = 2,
};

enum class Type : u32 {
    DEFAULT = 0,
    BASIC_LATIN = 1,
    URL = 2,
    MAIL = 3,
    NUMBER = 4,
};

enum class EnterLabel : u32 {
    DEFAULT = 0,
    SEND = 1,
    SEARCH = 2,
    GO = 3,
};

constexpr u32 OPTION_MULTILINE = 0x1;
constexpr u32 OPTION_NO_AUTO_CAPITALIZATION = 0x2;
constexpr u32 OPTION_PASSWORD = 0x4;
constexpr u32 OPTION_USE_OVER_2K_COORDINATES = 0x4000;

constexpr u32 MAX_TEXT_LENGTH = 2048;

// Gives the text the game would have instead of the source. Returns 0 if it does.
using TextFilter = s32 PS5_SYSV_ABI (*)(char16_t* out_text, u32* out_length, const char16_t* text,
                                        u32 length);

struct Param {
    s32 user_id;
    Type type;
    u64 supported_languages;
    EnterLabel enter_label;
    u32 input_method;
    TextFilter filter;
    u32 option;
    u32 max_text_length;         // in UTF-16 units, without the zero that ends it
    char16_t* input_text_buffer; // the text there is at first, and what the user makes of it
    float posx;
    float posy;
    u32 horizontal_alignment;
    u32 vertical_alignment;
    const char16_t* placeholder;
    const char16_t* title;
    s8 reserved[16];
};
static_assert(sizeof(Param) == 0x60);

struct DialogResult {
    EndStatus end_status;
    s8 reserved[12];
};
static_assert(sizeof(DialogResult) == 0x10);

struct PositionAndForm {
    u32 type; // PANEL_TYPE_DIALOG
    float posx;
    float posy;
    u32 horizontal_alignment;
    u32 vertical_alignment;
    u32 width;
    u32 height;
};
constexpr u32 PANEL_TYPE_DIALOG = 2;

// extended is the panel's colors and the like, which this one doesn't have.
Error PS5_SYSV_ABI sceImeDialogInit(const Param* param, const void* extended);
Status PS5_SYSV_ABI sceImeDialogGetStatus();
Error PS5_SYSV_ABI sceImeDialogGetResult(DialogResult* result);
Error PS5_SYSV_ABI sceImeDialogAbort();
Error PS5_SYSV_ABI sceImeDialogForceClose();
Error PS5_SYSV_ABI sceImeDialogTerm();
Error PS5_SYSV_ABI sceImeDialogGetPanelSize(const Param* param, u32* width, u32* height);
Error PS5_SYSV_ABI sceImeDialogGetPanelSizeExtended(const Param* param, const void* extended,
                                                    u32* width, u32* height);
Error PS5_SYSV_ABI sceImeDialogGetPanelPositionAndForm(PositionAndForm* form);

/// An open dialog. Its texts are UTF-8.
struct Dialog {
    u64 id; // a new one for each dialog
    Type type;
    EnterLabel enter_label;
    bool is_multiline;
    bool is_password;
    bool is_capitalized; // starts with a capital letter
    u32 max_length;      // in UTF-16 units
    std::string title;
    std::string placeholder;
    std::string text; // what there is at first

    // For libSceIme's, which the game draws too: what the window makes of the text goes to it at
    // once, and the game can change it.
    bool is_live = false;
    u32 caret = 0;          // in UTF-16 units
    u64 text_revision = 0;  // new when the game sets the text, and the caret with it
    u64 caret_revision = 0; // or the caret
    // Where the window is in the game's picture, from 0 to 1, and which of its points is there.
    float x = 0.5f;
    float y = 0.5f;
    float pivot_x = 0.5f;
    float pivot_y = 0.5f;
};

/// The next dialog's ID, whichever library's.
u64 NextDialogId();

/// There's one window, for one of the two libraries at a time. False if it's used.
bool UseWindow();
void StopUsingWindow();

std::string ToUtf8(std::u16string_view text);
/// Of the window's text, which is well formed: anything else is left out.
std::u16string ToUtf16(std::string_view text);

/// What the game's filter makes of the text, on the game's thread. The text itself if it fails.
std::u16string Filter(TextFilter filter, const std::u16string& text, u32 max_length);

/// For the window that shows the dialog: the open one, and that the user ended it, with the text or
/// without. A dialog that's no longer open isn't ended again.
std::optional<Dialog> GetOpenDialog();
bool IsDialogOpen();
void Finish(u64 id, const std::string& text);
void Cancel(u64 id);

/// Closes the last game's dialog.
void Reset();

void RegisterLib(HleModuleDefinition& module);

} // namespace Libraries::ImeDialog
