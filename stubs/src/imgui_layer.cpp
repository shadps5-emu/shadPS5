// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

// ImGui's layers, for the tests that run the game's libraries without ImGui's renderer: a
// layer is kept in a list the tests can draw, as the renderer would draw it.

#include <algorithm>
#include <mutex>
#include <vector>

#include "imgui/imgui_layer.h"

namespace ImGui {

std::mutex g_stub_layers_mutex;
std::vector<Layer*> g_stub_layers;

void Layer::AddLayer(Layer* layer) {
  std::scoped_lock lock{g_stub_layers_mutex};
  g_stub_layers.push_back(layer);
}

void Layer::RemoveLayer(Layer* layer) {
  std::scoped_lock lock{g_stub_layers_mutex};
  std::erase(g_stub_layers, layer);
}

} // namespace ImGui
