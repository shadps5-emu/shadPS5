// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-18  Copied from shadPS4 Emulator Project.
//   2026-12-24  Divides in the wider type. Dispatches over 65535 threads were cut.

#pragma once

#include <cstddef>
#include <type_traits>

namespace Common {

/// Ceiled integer division.
template <typename N, typename D>
    requires std::is_integral_v<N> && std::is_unsigned_v<D>
[[nodiscard]] constexpr N DivCeil(N number, D divisor) {
    // In the wider type: a divisor of 16 bits must not cut a number of 32.
    using Wide = std::common_type_t<N, D>;
    return static_cast<N>((static_cast<Wide>(number) + divisor - 1) / divisor);
}

/// Ceiled integer division with logarithmic divisor in base 2
template <typename N, typename D>
    requires std::is_integral_v<N> && std::is_unsigned_v<D>
[[nodiscard]] constexpr N DivCeilLog2(N value, D alignment_log2) {
    using Wide = std::common_type_t<N, D>;
    return static_cast<N>((static_cast<Wide>(value) + (Wide(1) << alignment_log2) - 1) >>
                          alignment_log2);
}

} // namespace Common
