// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-12-23  Which stats an event moves, by the game's own files, from MIT-licensed code.

#pragma once

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "common/types.h"

namespace Libraries::Np::Trophies {

// A number the game set in an event, with the type it set it as. A negative one is sign-extended.
struct Number {
    enum class Type : u8 { Int32, UInt32, Int64, UInt64 };

    Type type;
    u64 value;

    bool IsNegative() const {
        return (type == Type::Int32 || type == Type::Int64) && static_cast<s64>(value) < 0;
    }
};

// The numbers right in an event, by name.
using Numbers = std::map<std::string, Number, std::less<>>;
// The stats an event's or a user's are, by their ids.
using Stats = std::map<u64, u64>;

struct StatRule {
    u64 stat_id;
    std::string property;
    Number::Type type;
    bool is_max; // it only goes up, where the others are the last value they were given
    u64 initial_value;
};

// What the game's uds container says of each of its events, by the event's name.
using StatRules = std::map<std::string, std::vector<StatRule>, std::less<>>;

// From stats_definition.json and stats_extraction.json. What isn't supported is left out, so a
// trophy that needs it isn't unlocked, and none is that shouldn't be.
StatRules ParseStatRules(const nlohmann::json& definition, const nlohmann::json& extraction);

// The stats event sets, and what to. Those that only go up are kept in max_stats.
Stats ApplyStatRules(const StatRules& rules, std::string_view event, const Numbers& numbers,
                     Stats& max_stats);

} // namespace Libraries::Np::Trophies
