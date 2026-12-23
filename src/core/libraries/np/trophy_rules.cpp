// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-12-23  The rules for a game's stats, from MIT-licensed code: the "latest" and "max" ones
//               of a number right in the event, set with the type the stat has.

#include <algorithm>
#include <charconv>
#include <limits>
#include <optional>
#include <utility>

#include <nlohmann/json.hpp>

#include "core/libraries/np/trophy_rules.h"

namespace Libraries::Np::Trophies {

using nlohmann::json;

namespace {

// The files have their numbers as numbers or as text.
std::optional<u64> ToUnsigned(const json& value) {
    if (value.is_number_unsigned()) {
        return value.get<u64>();
    }
    if (!value.is_string()) {
        return std::nullopt;
    }
    const auto& text = value.get_ref<const std::string&>();
    const char* const end = text.data() + text.size();
    u64 number = 0;
    const auto [stop, error] = std::from_chars(text.data(), end, number);
    return error == std::errc{} && stop == end ? std::optional{number} : std::nullopt;
}

// The member of an object, or null.
const json& Member(const json& object, const char* name) {
    static const json null;
    const auto it = object.is_object() ? object.find(name) : object.end();
    return it != object.end() ? *it : null;
}

std::optional<StatRule> ParseStat(const json& stat) {
    const auto id = ToUnsigned(Member(stat, "statId"));
    const auto& aggregation = Member(stat, "aggregation");
    const auto& type = Member(stat, "dataType");
    const bool is_max = aggregation == "max";
    if (!id || (!is_max && aggregation != "latest")) {
        return std::nullopt;
    }
    StatRule rule{*id, {}, Number::Type::UInt64, is_max, 0};
    u64 limit = std::numeric_limits<u64>::max();
    if (type == "uint32") {
        rule.type = Number::Type::UInt32;
        limit = std::numeric_limits<u32>::max();
    } else if (type == "int64") {
        // One that can be negative, as it is without a minValue, isn't supported.
        if (!is_max || !stat.contains("minValue")) {
            return std::nullopt;
        }
        rule.type = Number::Type::Int64;
        limit = std::numeric_limits<s64>::max();
    } else if (type != "uint64") {
        return std::nullopt;
    }
    // Nor is one with limits of its own.
    if ((stat.contains("minValue") && ToUnsigned(stat["minValue"]) != 0) ||
        (stat.contains("maxValue") && ToUnsigned(stat["maxValue"]) != limit)) {
        return std::nullopt;
    }
    if (stat.contains("initialValue")) {
        const auto initial = ToUnsigned(stat["initialValue"]);
        if (!initial || *initial > limit) {
            return std::nullopt;
        }
        rule.initial_value = *initial;
    }
    return rule;
}

// The property of "$.property", or nothing if it's a longer path.
std::string_view PropertyOf(const json& input) {
    if (!input.is_string()) {
        return {};
    }
    const std::string_view path = input.get_ref<const std::string&>();
    constexpr std::string_view allowed =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_";
    if (!path.starts_with("$.") || path.find_first_not_of(allowed, 2) != path.npos) {
        return {};
    }
    return path.substr(2);
}

} // namespace

StatRules ParseStatRules(const json& definition, const json& extraction) {
    std::map<u64, StatRule> stats;
    for (const auto& entry : Member(definition, "statDefinitionArray")) {
        if (auto stat = ParseStat(entry)) {
            stats.emplace(stat->stat_id, *std::move(stat));
        }
    }
    StatRules rules;
    for (const auto& entry : Member(extraction, "statsExtractionRuleArray")) {
        // With a condition besides the event's name, it isn't for all of these events.
        const auto& condition = Member(entry, "condition");
        const auto& event = Member(condition, "eventName");
        const auto& action = Member(entry, "action");
        const auto property = PropertyOf(Member(action, "input"));
        const auto id = ToUnsigned(Member(Member(action, "output"), "statId"));
        if (!event.is_string() || condition.size() != 1 || property.empty() || !id ||
            !stats.contains(*id)) {
            continue;
        }
        auto rule = stats.at(*id);
        rule.property = property;
        rules[event.get<std::string>()].push_back(std::move(rule));
    }
    return rules;
}

Stats ApplyStatRules(const StatRules& rules, std::string_view event, const Numbers& numbers,
                     Stats& max_stats) {
    Stats moved;
    const auto found = rules.find(event);
    if (found == rules.end()) {
        return moved;
    }
    for (const auto& rule : found->second) {
        const auto number = numbers.find(rule.property);
        if (number == numbers.end() || number->second.type != rule.type ||
            number->second.IsNegative()) {
            continue;
        }
        u64 value = number->second.value;
        if (rule.is_max) {
            auto& stat = max_stats.try_emplace(rule.stat_id, rule.initial_value).first->second;
            stat = std::max(stat, value);
            value = stat;
        }
        moved[rule.stat_id] = value;
    }
    return moved;
}

} // namespace Libraries::Np::Trophies
