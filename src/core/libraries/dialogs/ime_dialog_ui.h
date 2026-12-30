// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-30  The window of libSceImeDialog: a text field, which takes the computer's keyboard,
//   and
//               keys under it for the gamepad and the mouse. A layer that's always there.
//   2026-12-30  For libSceIme too.

#pragma once

#include <string>
#include <vector>
#include <imgui.h>

#include "common/types.h"
#include "imgui/imgui_layer.h"

namespace Libraries::ImeDialog {

struct Dialog;

class ImeDialogUi final : public ImGui::Layer {
public:
    void Draw() override;
    bool ShouldKeepDrawing() override;
    void OnShutdown() override;

private:
    enum class Action {
        Text, // the key's own
        Shift,
        Symbols,
        Left,
        Right,
        Newline,
        Delete,
        Cancel,
        Done,
    };
    struct Key {
        Action action;
        std::string text; // what it types, or its name
        float width;      // in letters
    };
    using Rows = std::vector<std::vector<Key>>;

    // Takes the gamepad for the dialog, or gives it back.
    void TakeGamepad(bool take);
    void Open(const Dialog& dialog);
    Rows GetKeys(const Dialog& dialog) const;
    void Press(const Key& key);
    // The gamepad moves over the keys and presses them, and has buttons of its own for some.
    void HandleGamepad(const Rows& rows);
    void MoveVertically(const Rows& rows, int step);
    // Draws the keys, and the mouse presses them. True if it's over them.
    bool DrawKeys(const Rows& rows);
    void DrawField(const Dialog& dialog);
    // Tells the library what the user did.
    void Report(const Dialog& dialog);
    static int FieldCallback(ImGuiInputTextCallbackData* data);

    u64 drawn_id = 0; // the dialog in the last frame
    bool has_gamepad = false;
    ImVec2 window_size{};

    std::vector<char> text; // the field's, with the zero that ends it
    u32 max_length = 0;     // in UTF-16 units
    int field_type = 0;
    // What the keys did since the field last took it, as the field has the caret.
    std::vector<Key> pending;
    // For the field the next time it has the keyboard, when ImGui selects all of it, so that the
    // next letter would replace it: where the caret goes, in UTF-16 units, or -1.
    int caret_to_set = -1;
    u32 caret = 0; // where it is
    // The game's changes that the field has.
    u64 text_revision = 0;
    u64 caret_revision = 0;
    bool sets_text = false; // the field is to take the text again
    std::string game_text;
    // The button that made the game open the dialog is still down, and isn't for it.
    bool is_waiting = false;
    bool is_shifted = false;
    bool has_symbols = false;
    bool is_done = false;
    bool is_canceled = false;
    size_t row = 0;
    size_t column = 0;
};

} // namespace Libraries::ImeDialog
