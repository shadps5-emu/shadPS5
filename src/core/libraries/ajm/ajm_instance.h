// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-25  libSceAjm's instances: they run a job on their decoder, as shadPS4's do.

#pragma once

#include <memory>
#include <span>
#include <vector>

#include "common/types.h"
#include "core/libraries/ajm/ajm_batch.h"
#include "core/libraries/ajm/ajm_codec.h"

namespace Libraries::Ajm {

class Instance {
public:
    Instance(AjmCodecType type, u64 flags);

    bool HasCodec() const {
        return codec != nullptr;
    }
    void Run(const Job& job);

private:
    s32 Control(const Job& job);
    s32 SetGapless(const AjmSidebandGaplessDecode& value);
    // The bytes of the next frame's samples that are output.
    u64 NextOutputSize() const;
    // Writes the samples that the stream has, and returns how many of a channel there was room for.
    u32 Output(std::vector<std::span<u8>>& outputs, bool& has_room);

    AjmFormatEncoding encoding;
    bool is_gapless_loop;
    std::unique_ptr<Codec> codec;
    Gapless gapless;
    Pcm pcm;
    std::vector<u8> converted;
    u64 total_samples{};
};

} // namespace Libraries::Ajm
