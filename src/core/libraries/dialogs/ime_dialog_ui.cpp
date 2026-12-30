// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-30  The window of libSceImeDialog. ImGui's text field has the text, the caret and the
//               computer's keyboard all the time; the keys under it aren't ImGui's buttons, which
//               would take the keyboard from it, and give it what they type.
//   2026-12-30  libSceIme's text, which the game can change, and draws too.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>
#include <imgui.h>

#include "core/libraries/dialogs/ime.h"
#include "core/libraries/dialogs/ime_dialog.h"
#include "core/libraries/dialogs/ime_dialog_ui.h"
#include "imgui/imgui_std.h"
#include "imgui/renderer/imgui_core.h"

namespace Libraries::ImeDialog {

using namespace ImGui;

namespace {

constexpr float WINDOW_WIDTH = 760.0f;
constexpr float MAX_KEY_HEIGHT = 40.0f;
constexpr float KEY_SPACING = 5.0f;
constexpr float KEYS_WIDTH = 10.0f; // in letters

// The window has these while the dialog is open, and ImGui's navigation doesn't.
constexpr std::array GAMEPAD_KEYS = {
    ImGuiKey_GamepadStart,     ImGuiKey_GamepadFaceLeft,   ImGuiKey_GamepadFaceRight,
    ImGuiKey_GamepadFaceUp,    ImGuiKey_GamepadFaceDown,   ImGuiKey_GamepadDpadLeft,
    ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadDpadUp,     ImGuiKey_GamepadDpadDown,
    ImGuiKey_GamepadL1,        ImGuiKey_GamepadR1,         ImGuiKey_GamepadL2,
    ImGuiKey_GamepadR2,        ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight,
    ImGuiKey_GamepadLStickUp,  ImGuiKey_GamepadLStickDown,
};

const char* GetDoneLabel(EnterLabel label) {
    switch (label) {
    case EnterLabel::SEND:
        return "Send";
    case EnterLabel::SEARCH:
        return "Search";
    case EnterLabel::GO:
        return "Go";
    case EnterLabel::DEFAULT:
        break;
    }
    return "Done";
}

// The start of the character before pos.
int Previous(const char* text, int pos) {
    do {
        pos--;
    } while (pos > 0 && (text[pos] & 0xC0) == 0x80);
    return std::max(pos, 0);
}

int Next(const char* text, int size, int pos) {
    do {
        pos++;
    } while (pos < size && (text[pos] & 0xC0) == 0x80);
    return std::min(pos, size);
}

// A character's UTF-16 units, by its first byte in UTF-8.
u32 NumUnits(char c) {
    const auto byte = static_cast<u8>(c);
    return (byte & 0xC0) == 0x80 ? 0 : byte >= 0xF0 ? 2 : 1;
}

u32 NumUnits(std::string_view text) {
    u32 count = 0;
    for (const char c : text) {
        count += NumUnits(c);
    }
    return count;
}

// Where in the text so many units are.
int FindUnits(std::string_view text, u32 units) {
    int pos = 0;
    const int size = static_cast<int>(text.size());
    for (u32 count = 0; count < units && pos < size;) {
        count += NumUnits(text[pos]);
        pos = Next(text.data(), size, pos);
    }
    return pos;
}

bool IsAllowed(Type type, u32 c) {
    switch (type) {
    case Type::NUMBER:
        return (c >= '0' && c <= '9') || c == '-' || c == '.';
    case Type::BASIC_LATIN:
        return c == '\n' || (c >= 0x20 && c < 0x7F);
    default:
        return true;
    }
}

} // namespace

bool ImeDialogUi::ShouldKeepDrawing() {
    // Once more after it closes.
    return has_gamepad || IsDialogOpen() || Ime::IsOpen();
}

void ImeDialogUi::OnShutdown() {
    TakeGamepad(false);
    drawn_id = 0;
}

void ImeDialogUi::TakeGamepad(bool take) {
    if (take && !has_gamepad) {
        Core::AcquireGamepadInputCapture();
    } else if (!take && has_gamepad) {
        Core::ReleaseGamepadInputCapture();
    }
    has_gamepad = take;
}

void ImeDialogUi::Open(const Dialog& dialog) {
    drawn_id = dialog.id;
    // A unit takes 3 bytes at most.
    text.assign(size_t{dialog.max_length} * 3 + 1, '\0');
    std::ranges::copy(dialog.text, text.begin());
    max_length = dialog.max_length;
    field_type = static_cast<int>(dialog.type);
    pending.clear();
    caret = NumUnits(dialog.text);
    caret_to_set = static_cast<int>(caret);
    text_revision = dialog.text_revision;
    caret_revision = dialog.caret_revision;
    sets_text = false;
    is_waiting = true;
    is_shifted = dialog.is_capitalized && dialog.text.empty();
    has_symbols = false;
    is_done = false;
    is_canceled = false;
    row = 0;
    column = 0;
}

ImeDialogUi::Rows ImeDialogUi::GetKeys(const Dialog& dialog) const {
    Rows rows;
    const auto add = [&](std::string_view letters, float width = 1.0f) {
        auto& keys = rows.emplace_back();
        for (const char c : letters) {
            keys.push_back({Action::Text, std::string(1, c), width});
        }
    };
    const char* done = GetDoneLabel(dialog.enter_label);
    if (dialog.type == Type::NUMBER) {
        constexpr float WIDTH = KEYS_WIDTH / 3.0f;
        add("123", WIDTH);
        add("456", WIDTH);
        add("789", WIDTH);
        add("-0.", WIDTH);
        rows.push_back({{Action::Left, "<", 1.0f},
                        {Action::Right, ">", 1.0f},
                        {Action::Delete, "Delete", 2.5f},
                        {Action::Cancel, "Cancel", 2.5f},
                        {Action::Done, done, 3.0f}});
        return rows;
    }
    if (has_symbols) {
        add("1234567890");
        add("!@#$%^&*()");
        add("-_=+[]{}\\|");
        add(";:'\"<>/?`~");
    } else if (is_shifted) {
        add("1234567890");
        add("QWERTYUIOP");
        add("ASDFGHJKL'");
        add("ZXCVBNM,.?");
    } else {
        add("1234567890");
        add("qwertyuiop");
        add("asdfghjkl'");
        add("zxcvbnm,.?");
    }
    if (!has_symbols && dialog.type == Type::MAIL) {
        rows[2].back().text = "@";
        rows[3].back().text = "_";
    } else if (!has_symbols && dialog.type == Type::URL) {
        rows[2].back().text = "/";
        rows[3].back().text = ":";
    }
    auto& keys = rows.emplace_back();
    keys = {{Action::Shift, "Shift", 1.1f},
            {Action::Symbols, has_symbols ? "abc" : "#+=", 0.9f},
            {Action::Left, "<", 0.6f},
            {Action::Right, ">", 0.6f},
            {Action::Text, " ", dialog.is_multiline ? 1.6f : 2.7f}};
    if (dialog.is_multiline) {
        keys.push_back({Action::Newline, "Enter", 1.1f});
    }
    keys.push_back({Action::Delete, "Delete", 1.3f});
    keys.push_back({Action::Cancel, "Cancel", 1.3f});
    keys.push_back({Action::Done, done, 1.5f});
    return rows;
}

void ImeDialogUi::Press(const Key& key) {
    switch (key.action) {
    case Action::Shift:
        is_shifted = !is_shifted;
        has_symbols = false;
        break;
    case Action::Symbols:
        has_symbols = !has_symbols;
        break;
    case Action::Cancel:
        is_canceled = true;
        break;
    case Action::Done:
        is_done = true;
        break;
    case Action::Text:
        // Shift is for one letter.
        if (!has_symbols && key.text[0] >= 'A' && key.text[0] <= 'Z') {
            is_shifted = false;
        }
        pending.push_back(key);
        break;
    case Action::Left:
    case Action::Right:
    case Action::Newline:
    case Action::Delete:
        pending.push_back(key);
        break;
    }
}

void ImeDialogUi::MoveVertically(const Rows& rows, int step) {
    // To the key that's closest to the middle of this one.
    const auto middle = [&](size_t of_row, size_t of_column) {
        float x = 0.0f;
        for (size_t i = 0; i < of_column; i++) {
            x += rows[of_row][i].width;
        }
        return x + rows[of_row][of_column].width / 2.0f;
    };
    const float x = middle(row, column);
    row = (row + rows.size() + static_cast<size_t>(step)) % rows.size();
    size_t closest = 0;
    for (size_t i = 1; i < rows[row].size(); i++) {
        if (std::abs(middle(row, i) - x) < std::abs(middle(row, closest) - x)) {
            closest = i;
        }
    }
    column = closest;
}

void ImeDialogUi::HandleGamepad(const Rows& rows) {
    const ImGuiID owner = GetID("Gamepad");
    for (const auto key : GAMEPAD_KEYS) {
        SetKeyOwner(key, owner);
    }
    const auto is_pressed = [&](ImGuiKey key, bool repeat = true) {
        return IsKeyPressed(key, repeat ? ImGuiInputFlags_Repeat : ImGuiInputFlags_None, owner);
    };
    if (is_waiting) {
        return;
    }
    // The layout may have changed.
    row = std::min(row, rows.size() - 1);
    column = std::min(column, rows[row].size() - 1);

    if (is_pressed(ImGuiKey_GamepadDpadUp) || is_pressed(ImGuiKey_GamepadLStickUp)) {
        MoveVertically(rows, -1);
    }
    if (is_pressed(ImGuiKey_GamepadDpadDown) || is_pressed(ImGuiKey_GamepadLStickDown)) {
        MoveVertically(rows, 1);
    }
    const size_t num_columns = rows[row].size();
    if (is_pressed(ImGuiKey_GamepadDpadLeft) || is_pressed(ImGuiKey_GamepadLStickLeft)) {
        column = (column + num_columns - 1) % num_columns;
    }
    if (is_pressed(ImGuiKey_GamepadDpadRight) || is_pressed(ImGuiKey_GamepadLStickRight)) {
        column = (column + 1) % num_columns;
    }
    if (is_pressed(ImGuiKey_GamepadFaceDown)) {
        Press(rows[row][column]);
    }
    if (is_pressed(ImGuiKey_GamepadFaceLeft)) {
        Press({Action::Delete, "", 0.0f});
    }
    if (is_pressed(ImGuiKey_GamepadFaceUp) && field_type != static_cast<int>(Type::NUMBER)) {
        Press({Action::Text, " ", 0.0f});
    }
    if (is_pressed(ImGuiKey_GamepadL1)) {
        Press({Action::Left, "", 0.0f});
    }
    if (is_pressed(ImGuiKey_GamepadR1)) {
        Press({Action::Right, "", 0.0f});
    }
    if (is_pressed(ImGuiKey_GamepadL2, false)) {
        Press({Action::Shift, "", 0.0f});
    }
    if (is_pressed(ImGuiKey_GamepadR2, false) || is_pressed(ImGuiKey_GamepadStart, false)) {
        Press({Action::Done, "", 0.0f});
    }
    if (is_pressed(ImGuiKey_GamepadFaceRight, false)) {
        Press({Action::Cancel, "", 0.0f});
    }
}

bool ImeDialogUi::DrawKeys(const Rows& rows) {
    auto& draw_list = *GetWindowDrawList();
    // Lower in a small window, so that they all fit.
    const float key_height = std::min(MAX_KEY_HEIGHT, GetIO().DisplaySize.y / 18.0f);
    const ImVec2 start = GetCursorScreenPos();
    const float letter = GetContentRegionAvail().x / KEYS_WIDTH;
    const ImVec2 size{letter * KEYS_WIDTH,
                      static_cast<float>(rows.size()) * (key_height + KEY_SPACING)};
    const bool is_hovered = IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) &&
                            IsMouseHoveringRect(start, start + size);
    const Key* clicked = nullptr;
    float y = start.y;
    for (size_t i = 0; i < rows.size(); i++) {
        float x = start.x;
        for (size_t j = 0; j < rows[i].size(); j++) {
            const auto& key = rows[i][j];
            const ImVec2 min{x, y};
            const ImVec2 max{x + key.width * letter - KEY_SPACING, y + key_height};
            x += key.width * letter;
            const bool is_under_mouse = is_hovered && IsMouseHoveringRect(min, max);
            if (is_under_mouse && IsMouseClicked(ImGuiMouseButton_Left, true)) {
                clicked = &key;
                row = i;
                column = j;
            }
            const bool is_on = key.action == Action::Shift && is_shifted && !has_symbols;
            const auto color = is_under_mouse || is_on ? ImGuiCol_ButtonHovered : ImGuiCol_Button;
            draw_list.AddRectFilled(min, max, GetColorU32(color), 4.0f);
            if (i == row && j == column) {
                draw_list.AddRect(min, max, GetColorU32(ImGuiCol_NavCursor), 4.0f, 0, 2.0f);
            }
            const char* label = key.text == " " ? "Space" : key.text.c_str();
            RenderTextClipped(min, max, label, nullptr, nullptr, {0.5f, 0.5f});
        }
        y += key_height + KEY_SPACING;
    }
    Dummy(size);
    if (clicked != nullptr) {
        Press(*clicked);
    }
    return is_hovered;
}

int ImeDialogUi::FieldCallback(ImGuiInputTextCallbackData* data) {
    auto& ui = *static_cast<ImeDialogUi*>(data->UserData);
    const auto type = static_cast<Type>(ui.field_type);
    switch (data->EventFlag) {
    case ImGuiInputTextFlags_CallbackCharFilter:
        return IsAllowed(type, data->EventChar) ? 0 : 1;
    case ImGuiInputTextFlags_CallbackAlways:
        if (std::exchange(ui.sets_text, false)) {
            data->DeleteChars(0, data->BufTextLen);
            data->InsertChars(0, ui.game_text.c_str());
        }
        if (const int units = std::exchange(ui.caret_to_set, -1); units >= 0) {
            data->CursorPos = FindUnits({data->Buf, static_cast<size_t>(data->BufTextLen)},
                                        static_cast<u32>(units));
            data->ClearSelection();
        }
        for (const auto& key : std::exchange(ui.pending, {})) {
            const bool has_selection = data->HasSelection();
            const int start = std::min(data->SelectionStart, data->SelectionEnd);
            const int end = std::max(data->SelectionStart, data->SelectionEnd);
            switch (key.action) {
            case Action::Left:
                data->CursorPos = has_selection ? start : Previous(data->Buf, data->CursorPos);
                break;
            case Action::Right:
                data->CursorPos =
                    has_selection ? end : Next(data->Buf, data->BufTextLen, data->CursorPos);
                break;
            default:
                if (has_selection) {
                    data->DeleteChars(start, end - start);
                    data->CursorPos = start;
                } else if (key.action == Action::Delete && data->CursorPos > 0) {
                    const int previous = Previous(data->Buf, data->CursorPos);
                    data->DeleteChars(previous, data->CursorPos - previous);
                    data->CursorPos = previous;
                }
                if (key.action != Action::Delete) {
                    const std::string typed = key.action == Action::Newline ? "\n" : key.text;
                    if (NumUnits({data->Buf, static_cast<size_t>(data->BufTextLen)}) +
                            NumUnits(typed) <=
                        ui.max_length) {
                        data->InsertChars(data->CursorPos, typed.c_str());
                    }
                }
                break;
            }
            data->ClearSelection();
        }
        [[fallthrough]];
    case ImGuiInputTextFlags_CallbackEdit: {
        // What the computer's keyboard typed or pasted over the limit goes, from the caret back.
        u32 count = NumUnits({data->Buf, static_cast<size_t>(data->BufTextLen)});
        while (count > ui.max_length) {
            const int end = data->CursorPos > 0 ? data->CursorPos : data->BufTextLen;
            const int previous = Previous(data->Buf, end);
            count -= NumUnits(data->Buf[previous]);
            data->DeleteChars(previous, end - previous);
            data->CursorPos = previous;
            data->ClearSelection();
        }
        ui.caret = NumUnits({data->Buf, static_cast<size_t>(data->CursorPos)});
        return 0;
    }
    default:
        return 0;
    }
}

void ImeDialogUi::DrawField(const Dialog& dialog) {
    constexpr ImGuiInputTextFlags FLAGS =
        ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_CallbackAlways |
        ImGuiInputTextFlags_CallbackCharFilter | ImGuiInputTextFlags_CallbackEdit;
    // Each dialog has a field of its own, or ImGui would keep the last one's text.
    PushID(static_cast<int>(dialog.id));
    const ImGuiID id = GetID("##text");
    const bool is_active = GetActiveID() == id;
    // What the game set since the last frame. The field takes it if it has the text.
    if (dialog.text_revision != text_revision) {
        text_revision = dialog.text_revision;
        caret_revision = dialog.caret_revision;
        game_text = dialog.text;
        caret = dialog.caret;
        caret_to_set = static_cast<int>(caret);
        sets_text = is_active;
        if (!is_active) {
            std::ranges::fill(text, '\0');
            std::ranges::copy(game_text, text.begin());
        }
    } else if (dialog.caret_revision != caret_revision) {
        caret_revision = dialog.caret_revision;
        caret = dialog.caret;
        caret_to_set = static_cast<int>(caret);
    }
    if (!is_active) {
        caret_to_set = static_cast<int>(caret);
        if (!is_waiting) {
            SetKeyboardFocusHere();
        }
    }
    // Escape would undo it all.
    const auto text_before = is_canceled ? text : std::vector<char>{};
    const u32 caret_before = caret;
    // The gamepad's buttons are the keys', and not the field's.
    auto& io = GetIO();
    const auto config_flags = io.ConfigFlags;
    io.ConfigFlags &= ~ImGuiConfigFlags_NavEnableGamepad;
    bool is_entered = false;
    const int size = static_cast<int>(text.size());
    if (dialog.is_multiline) {
        is_entered =
            InputTextMultiline("##text", text.data(), size, {-1.0f, GetTextLineHeight() * 5.0f},
                               FLAGS, FieldCallback, this);
    } else {
        SetNextItemWidth(-1.0f);
        is_entered = InputTextWithHint(
            "##text", dialog.placeholder.c_str(), text.data(), text.size(),
            FLAGS | (dialog.is_password ? ImGuiInputTextFlags_Password : ImGuiInputTextFlags_None),
            FieldCallback, this);
    }
    io.ConfigFlags = config_flags;
    PopID();
    if (is_canceled) {
        text = text_before;
        caret = caret_before;
    }
    is_done |= is_entered;
}

void ImeDialogUi::Draw() {
    auto dialog = GetOpenDialog();
    if (!dialog) {
        dialog = Ime::GetOpenDialog();
    }
    TakeGamepad(dialog.has_value());
    if (!dialog) {
        return;
    }
    const bool first_frame = dialog->id != drawn_id;
    if (first_frame) {
        Open(*dialog);
    }

    auto& io = GetIO();
    // Inside the screen, by the size it had in the last frame.
    const ImVec2 pos = io.DisplaySize * ImVec2{dialog->x, dialog->y} -
                       window_size * ImVec2{dialog->pivot_x, dialog->pivot_y};
    SetNextWindowPos(ImMax(ImMin(pos, io.DisplaySize - window_size), ImVec2{0.0f, 0.0f}));
    SetNextWindowSize({std::min(io.DisplaySize.x, WINDOW_WIDTH), 0.0f});
    SetNextWindowCollapsed(false);
    if (first_frame || !io.NavActive) {
        SetNextWindowFocus();
    }
    is_waiting =
        is_waiting && (std::ranges::any_of(GAMEPAD_KEYS, [](auto key) { return IsKeyDown(key); }) ||
                       IsKeyDown(ImGuiKey_Enter) || IsKeyDown(ImGuiKey_KeypadEnter));
    // Escape makes the field forget what was typed, so it's looked at first.
    is_canceled |= IsKeyPressed(ImGuiKey_Escape, false);
    if (Begin("Keyboard##ImeDialog", nullptr,
              ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings)) {
        window_size = GetWindowSize();
        if (!dialog->title.empty()) {
            TextWrapped("%s", dialog->title.c_str());
        }
        const auto rows = GetKeys(*dialog);
        HandleGamepad(rows);

        // The keys are under the field, and what the mouse does on them isn't for it, or it would
        // stop taking the keyboard.
        const ImVec2 field_pos = GetCursorPos();
        const float field_height =
            dialog->is_multiline ? GetTextLineHeight() * 5.0f : GetFrameHeight();
        const float spacing = GetStyle().ItemSpacing.y;
        SetCursorPosY(field_pos.y + field_height + spacing + GetTextLineHeight() + spacing);
        const bool is_on_keys = DrawKeys(rows);
        TextDisabled("Square: delete   Triangle: space   L1/R1: move   L2: shift   Options: %s",
                     GetDoneLabel(dialog->enter_label));
        const ImVec2 end_pos = GetCursorPos();

        SetCursorPos(field_pos);
        const bool was_clicked = io.MouseClicked[ImGuiMouseButton_Left];
        io.MouseClicked[ImGuiMouseButton_Left] = was_clicked && !is_on_keys;
        DrawField(*dialog);
        io.MouseClicked[ImGuiMouseButton_Left] = was_clicked;
        TextDisabled("%u/%u", NumUnits(std::string_view{text.data()}), max_length);
        SetCursorPos(end_pos);
        Dummy({0.0f, 0.0f});
    }
    End();

    Report(*dialog);
}

void ImeDialogUi::Report(const Dialog& dialog) {
    // Once the field has the last keys.
    const bool is_entered = is_done && pending.empty();
    if (!dialog.is_live) {
        if (is_canceled) {
            Cancel(dialog.id);
        } else if (is_entered) {
            Finish(dialog.id, text.data());
        }
        return;
    }
    // The field doesn't have what the game set yet.
    if (!sets_text && caret_to_set < 0) {
        Ime::Edit(dialog, text.data(), caret);
    }
    // The game closes it, or leaves it open.
    if (is_canceled || is_entered) {
        Ime::Press(dialog.id, !is_canceled);
        is_canceled = false;
        is_done = false;
        is_waiting = true;
    }
}

} // namespace Libraries::ImeDialog
