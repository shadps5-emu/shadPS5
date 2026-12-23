// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-23  From shadPS4's savedatadialog_ui.cpp: its window, items, messages and buttons.

#include <cmath>
#include <string_view>
#include <utility>
#include <imgui.h>
#include <imgui_internal.h>

#include "core/libraries/dialogs/save_data_dialog_ui.h"
#include "imgui/imgui_std.h"
#include "imgui/renderer/imgui_core.h"

namespace Libraries::SaveDataDialog {

namespace {

constexpr ImVec2 SAVE_ICON_SIZE{152.0f, 85.0f};
constexpr ImVec2 SAVE_ICON_PADDING{8.0f, 2.0f};
constexpr ImVec2 BUTTON_SIZE{100.0f, 30.0f};
constexpr float FOOTER_HEIGHT = BUTTON_SIZE.y + 15.0f;
constexpr float PROGRESS_BAR_WIDTH = 0.8f;

const char* Title(Type type) {
    switch (type) {
    case Type::Save:
        return "Save";
    case Type::Load:
        return "Load";
    case Type::Delete:
        return "Delete";
    default:
        return "";
    }
}

} // namespace

void SaveDataDialogLayer::Show(std::shared_ptr<const Dialog> dialog) {
    // The game's controller is the dialog's while there's one.
    if (m_dialog == nullptr && dialog != nullptr) {
        ImGui::Core::AcquireGamepadInputCapture();
    } else if (m_dialog != nullptr && dialog == nullptr) {
        ImGui::Core::ReleaseGamepadInputCapture();
    }
    m_dialog = std::move(dialog);
    m_icons.clear();
    if (m_dialog != nullptr) {
        for (const auto& item : m_dialog->items) {
            m_icons.push_back(item.icon.empty() ? ImGui::Picture{} : ImGui::Picture{item.icon});
        }
    }
}

bool SaveDataDialogLayer::ShouldKeepDrawing() {
    return m_dialog != nullptr || GetOpen() != nullptr;
}

void SaveDataDialogLayer::OnShutdown() {
    Show(nullptr);
}

void SaveDataDialogLayer::Draw() {
    auto open = GetOpen();
    const bool is_new = open != m_dialog;
    if (is_new) {
        Show(std::move(open));
    }
    if (m_dialog == nullptr) {
        return;
    }

    const auto& io = ImGui::GetIO();
    const ImVec2 size =
        m_dialog->mode == Mode::List
            ? ImMin(io.DisplaySize - ImVec2{200.0f, 100.0f}, ImVec2{1100.0f, 700.0f})
            : ImMin(io.DisplaySize, ImVec2{600.0f, 300.0f});
    ImGui::CentralizeNextWindow();
    ImGui::SetNextWindowSize(size);
    ImGui::SetNextWindowCollapsed(false);
    if (is_new || !io.NavActive) {
        ImGui::SetNextWindowFocus();
    }
    if (ImGui::Begin("Save Data Dialog##SaveDataDialog", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoDocking)) {
        ImGui::DrawPrettyBackground();

        ImGui::Separator();
        ImGui::SetWindowFontScale(1.7f);
        ImGui::TextUnformatted(Title(m_dialog->type));
        ImGui::SetWindowFontScale(1.0f);
        ImGui::Separator();

        ImGui::BeginGroup();
        if (m_dialog->mode == Mode::List) {
            DrawList(is_new);
        } else {
            DrawMessage(is_new);
        }
        ImGui::EndGroup();
    }
    ImGui::End();
}

void SaveDataDialogLayer::DrawItem(size_t index, bool clickable) {
    constexpr float text_spacing = 0.95f;
    const auto& item = m_dialog->items[index];
    const auto& icon = m_icons[index];

    auto& ctx = *ImGui::GetCurrentContext();
    auto& window = *ctx.CurrentWindow;
    const ImVec2 outer_pos = window.DC.CursorPos;
    const ImVec2 pos = outer_pos + SAVE_ICON_PADDING;
    const ImVec2 size{ImGui::GetContentRegionAvail().x - SAVE_ICON_PADDING.x,
                      SAVE_ICON_SIZE.y + SAVE_ICON_PADDING.y};
    const ImRect bb{outer_pos, outer_pos + size + SAVE_ICON_PADDING};
    const ImGuiID id = ImGui::GetID(static_cast<int>(index));

    ImGui::ItemSize(size + ImVec2{0.0f, SAVE_ICON_PADDING.y * 2.0f});
    if (!ImGui::ItemAdd(bb, id)) {
        return;
    }
    window.DrawList->AddRectFilled(bb.Min + SAVE_ICON_PADDING, bb.Max - SAVE_ICON_PADDING,
                                   ImGui::GetColorU32(ImVec4{0.3f, 0.3f, 0.3f, 1.0f}));

    bool hovered = false;
    if (clickable) {
        bool held = false;
        if (ImGui::ButtonBehavior(bb, id, &hovered, &held)) {
            Choose(*m_dialog, item);
        }
        ImGui::RenderNavCursor(bb, id);
    }

    if (icon) {
        window.DrawList->AddImage(icon.Id(), pos, pos + SAVE_ICON_SIZE);
    } else {
        window.DrawList->AddRectFilled(pos, pos + SAVE_ICON_SIZE,
                                       ImGui::GetColorU32(ImVec4{0.7f, 0.7f, 0.7f, 1.0f}));
    }

    ImVec2 text_pos = pos + ImVec2{SAVE_ICON_SIZE.x + 5.0f, 2.0f};
    const auto draw_text = [&](std::string_view text, float x = 0.0f) {
        ImGui::RenderText(text_pos + ImVec2{x, 0.0f}, text.data(), text.data() + text.size(),
                          false);
    };
    ImGui::SetWindowFontScale(1.5f);
    draw_text(item.title);
    text_pos.y += ctx.FontSize * text_spacing;
    ImGui::SetWindowFontScale(1.1f);

    if (item.is_corrupted) {
        text_pos.y -= ctx.FontSize * text_spacing * 0.3f;
        const int bright = static_cast<int>(std::abs(std::sin(ctx.Time) * 0.15 * 255.0));
        ImGui::PushStyleColor(ImGuiCol_Text, IM_COL32(bright + 216, bright, bright, 0xFF));
        draw_text("Corrupted");
        ImGui::PopStyleColor();
        text_pos.y += ctx.FontSize * text_spacing * 0.8f;
    }
    if (m_dialog->style == ItemStyle::TitleSubtitleDateSize) {
        draw_text(item.subtitle);
        text_pos.y += ctx.FontSize * text_spacing;
    }
    draw_text(item.date);
    draw_text(item.size,
              item.date.empty() ? 0.0f : ImGui::CalcTextSize(item.date.c_str()).x + 15.0f);
    text_pos.y += ctx.FontSize * text_spacing;
    if (m_dialog->style == ItemStyle::TitleDateSizeSubtitle) {
        draw_text(item.subtitle);
    }
    ImGui::SetWindowFontScale(1.0f);

    if (hovered) {
        window.DrawList->AddRect(bb.Min, bb.Max, ImGui::GetColorU32(ImGuiCol_Border), 0.0f, 0,
                                 2.0f);
    }
}

void SaveDataDialogLayer::DrawList(bool is_new) {
    constexpr float footer_height = 30.0f;
    ImVec2 available = ImGui::GetContentRegionAvail();
    available.y -= footer_height + 1.0f;

    ImGui::BeginChild("##ScrollingRegion", available, ImGuiChildFlags_NavFlattened);
    for (size_t i = 0; i < m_dialog->items.size(); i++) {
        DrawItem(i, true);
        if (is_new && i == m_dialog->focused_item) {
            ImGui::SetItemCurrentNavFocus();
            ImGui::SetScrollHereY();
        }
    }
    ImGui::EndChild();

    ImGui::Separator();
    if (m_dialog->has_back) {
        constexpr const char* back = "Back";
        constexpr float pad = 7.0f;
        const ImVec2 button_size{ImMax(ImGui::CalcTextSize(back).x, 100.0f) + pad * 2.0f,
                                 footer_height - pad};
        ImGui::SetCursorPosX(ImGui::GetContentRegionAvail().x - button_size.x);
        if (ImGui::Button(back, button_size)) {
            GoBack(*m_dialog);
        }
        if ((is_new && m_dialog->items.empty()) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight)) {
            ImGui::SetItemCurrentNavFocus();
        }
    }
}

// Every dialog but a list: what it's about, the message, and the buttons or the progress bar.
void SaveDataDialogLayer::DrawMessage(bool is_new) {
    const ImVec2 window_size = ImGui::GetWindowSize();
    const auto& buttons = m_dialog->buttons;
    if (!m_dialog->items.empty()) {
        DrawItem(0, false);
    }

    const bool has_footer = !buttons.empty() || m_dialog->mode == Mode::ProgressBar;
    if (const auto& message = m_dialog->message; !message.empty()) {
        if (m_dialog->is_error) {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.0f, 0.0f, 1.0f));
        }
        ImGui::DrawCenteredText(message.data(), message.data() + message.size(),
                                ImGui::GetContentRegionAvail() -
                                    ImVec2{0.0f, has_footer ? FOOTER_HEIGHT : 0.0f});
        if (m_dialog->is_error) {
            ImGui::PopStyleColor();
        }
    }

    const float footer_y = window_size.y - FOOTER_HEIGHT + 5.0f;
    if (m_dialog->mode == Mode::ProgressBar) {
        ImGui::SetCursorPos({window_size.x * (1.0f - PROGRESS_BAR_WIDTH) / 2.0f, footer_y});
        ImGui::ProgressBar(static_cast<float>(m_dialog->progress.load()) / 100.0f,
                           {PROGRESS_BAR_WIDTH * window_size.x, BUTTON_SIZE.y});
    }
    ImGui::SetCursorPos(
        {(window_size.x - BUTTON_SIZE.x * static_cast<float>(buttons.size())) / 2.0f, footer_y});
    for (size_t i = 0; i < buttons.size(); i++) {
        if (i != 0) {
            ImGui::SameLine();
        }
        if (ImGui::Button(buttons[i].label, BUTTON_SIZE)) {
            Press(*m_dialog, buttons[i]);
        }
        // Going back goes to the last one, which refuses, and doesn't press it.
        if ((is_new && i == m_dialog->focused_button) ||
            (i + 1 == buttons.size() && ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight))) {
            ImGui::SetItemCurrentNavFocus();
        }
    }
}

} // namespace Libraries::SaveDataDialog
