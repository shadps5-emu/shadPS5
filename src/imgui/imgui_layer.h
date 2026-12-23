// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-08  Copied from shadPS4.
//   2026-12-23  OnShutdown, for what a layer has on the GPU.

#pragma once

namespace ImGui {

class Layer {
public:
    virtual ~Layer() = default;
    static void AddLayer(Layer* layer);
    static void RemoveLayer(Layer* layer);

    virtual void Draw() = 0;
    virtual bool ShouldKeepDrawing() {
        return true;
    }
    // Before ImGui ends, on the thread that ends it: the layer lets go of its textures.
    virtual void OnShutdown() {}
};

} // namespace ImGui