// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-FileCopyrightText: Copyright 2021 InoriRus
// SPDX-License-Identifier: GPL-2.0-or-later AND MIT
// History:
//   2026-12-23  Trophies from sce_sys/trophy2 and sce_sys/uds, which are read from the game and
//               not extracted. Reading them, and unlocking by an event, a stat, a trophy's progress
//               or, for the platinum, by the others, are from MIT-licensed code. What a user has is
//               in a JSON file of the user's trophy2/nobackup/data for each set.
//   2026-12-23  A set's title and groups, the trophies' other texts, and what a game asks of them.
//   2026-12-24  The ids of a set's trophies, and libSceNpTrophy2 is told of those unlocked.

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <utility>

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "common/singleton.h"
#include "core/emulator_settings.h"
#include "core/file_format/npbind.h"
#include "core/file_format/ucp.h"
#include "core/file_sys/fs.h"
#include "core/libraries/np/np_trophy2.h"
#include "core/libraries/np/trophies.h"
#include "core/user_manager.h"

namespace Libraries::Np::Trophies {

using nlohmann::json;
namespace fs = std::filesystem;

namespace {

constexpr char PLATINUM = 'P';

struct Trophy {
    s32 id = -1;
    std::string id_text; // as the game's files have it: "0007"
    char grade = 'B';
    s32 platinum_id = -1; // the platinum it counts for
    std::string name;
    std::string description;
    std::string reward;
    s32 group_id = -1; // the base game's
    bool hidden = false;
    bool has_reward = false;

    // The stat that unlocks it, if one does, and what it must be.
    std::optional<u64> stat_id;
    std::string comparator;
    std::optional<u64> target;
    bool progressive = false; // unlocked by its progress, and not at once
};

struct TrophySet {
    std::string np_comm_id;
    std::string version;
    std::string title;
    std::vector<Trophy> trophies;
    StatRules stat_rules;
    Ucp container;

    const Trophy* Find(s32 id) const {
        const auto it = std::ranges::find(trophies, id, &Trophy::id);
        return it != trophies.end() ? &*it : nullptr;
    }
};

// What a user has of a set.
struct UserTrophies {
    fs::path file;
    std::map<s32, u64> unlocked; // when, in seconds since 1970, by the trophy's id
    std::map<s32, u64> progress; // by the trophy's id
    Stats max_stats;
};

std::mutex g_mutex;
UnlockListener g_listener;
// By service label. One without trophies is empty.
std::vector<TrophySet> g_sets;
// By user and service label, read when first needed: a user may log in while the game runs.
std::map<std::pair<s32, u32>, UserTrophies> g_users;

json ParseJson(const std::optional<std::vector<u8>>& data) {
    return data ? json::parse(data->begin(), data->end(), nullptr, false) : json{};
}

const json& Member(const json& object, const char* name) {
    static const json null;
    const auto it = object.is_object() ? object.find(name) : object.end();
    return it != object.end() ? *it : null;
}

std::string TextOr(const json& value, std::string other = {}) {
    return value.is_string() ? value.get<std::string>() : std::move(other);
}

// A number, or text that's one.
std::optional<u64> NumberOf(const json& value) {
    if (value.is_number_unsigned()) {
        return value.get<u64>();
    }
    const auto text = TextOr(value);
    if (text.empty() || text.size() > 19 ||
        text.find_first_not_of("0123456789") != std::string::npos) {
        return std::nullopt;
    }
    return std::stoull(text);
}

std::optional<s32> IdOf(const json& value) {
    const auto number = NumberOf(value);
    return number && *number <= 0x7FFFFFFF ? std::optional{static_cast<s32>(*number)}
                                           : std::nullopt;
}

// The names of the files a set has for the languages, by the console's language.
constexpr std::string_view LOCALES[] = {
    "ja-JP", "en-US", "fr-FR",   "es-ES",   "de-DE",  "it-IT", "nl-NL", "pt-PT",
    "ru-RU", "ko-KR", "zh-Hant", "zh-Hans", "fi-FI",  "sv-SE", "da-DK", "no-NO",
    "pl-PL", "pt-BR", "en-GB",   "tr-TR",   "es-419", "ar-AE", "fr-CA", "cs-CZ",
    "hu-HU", "el-GR", "ro-RO",   "th-TH",   "vi-VN",  "id-ID", "uk-UA",
};

// The set's texts in the console's language, or in the set's own.
json ReadTexts(Ucp& container, const json& conf) {
    const auto read = [&](std::string_view locale) {
        return ParseJson(container.Read(fmt::format("tropmeta_{}.json", locale)));
    };
    const auto language = static_cast<u32>(EmulatorSettings.GetConsoleLanguage());
    if (language < std::size(LOCALES)) {
        if (auto texts = read(LOCALES[language]); texts.is_object()) {
            return texts;
        }
    }
    return read(TextOr(Member(conf, "defaultLanguage")));
}

// Reads the trophies of a set's container, whose tropconf.json is conf, and the set's title.
std::vector<Trophy> ReadTrophies(Ucp& container, const json& conf, std::string& title) {
    std::vector<Trophy> trophies;
    for (const auto& entry : Member(conf, "trophies")) {
        const auto id = IdOf(Member(entry, "id"));
        if (!id || std::ranges::find(trophies, *id, &Trophy::id) != trophies.end()) {
            LOG_WARNING(Lib_NpTrophy2, "Skipping a trophy with a bad id or one already seen");
            continue;
        }
        Trophy trophy;
        trophy.id = *id;
        trophy.id_text = TextOr(entry["id"], fmt::format("{:04}", *id));
        trophy.name = "Trophy " + trophy.id_text;
        if (const auto grade = TextOr(Member(entry, "grade")); !grade.empty()) {
            trophy.grade = grade.front();
        }
        trophy.platinum_id = IdOf(Member(entry, "platinumTrophyId")).value_or(-1);
        trophy.group_id = IdOf(Member(entry, "groupId")).value_or(-1);
        trophy.hidden = Member(entry, "hidden") == true;
        trophy.has_reward = Member(entry, "hasReward") == true;
        if (const auto& condition = Member(entry, "unlockCondition"); condition.is_object()) {
            trophy.stat_id = NumberOf(Member(condition, "udsStatId"));
            trophy.comparator = TextOr(Member(condition, "comparator"), "ge");
            // A bad one, as a negative one, is never reached.
            trophy.target = condition.contains("targetValue") ? NumberOf(condition["targetValue"])
                                                              : std::optional<u64>{1};
            trophy.progressive = Member(condition, "progressive") == true;
        }
        trophies.push_back(std::move(trophy));
    }

    const auto texts = ReadTexts(container, conf);
    const auto& metadata = Member(texts, "metadata");
    title = TextOr(Member(Member(metadata, "titleMetadata"), "name"));
    for (const auto& entry : Member(metadata, "trophyMetadata")) {
        const auto id = IdOf(Member(entry, "id"));
        const auto trophy = id ? std::ranges::find(trophies, *id, &Trophy::id) : trophies.end();
        if (trophy != trophies.end()) {
            trophy->name = TextOr(Member(entry, "name"), trophy->name);
            trophy->description = TextOr(Member(entry, "detail"));
            trophy->reward = TextOr(Member(entry, "reward"));
        }
    }
    return trophies;
}

Core::FileSys::MntPoints& Mounts() {
    return *Common::Singleton<Core::FileSys::MntPoints>::Instance();
}

StatRules ReadStatRules(u32 service_label) {
    const auto path = fmt::format("/app0/sce_sys/uds/uds{:02}.ucp", service_label);
    auto file = Mounts().Open(path);
    Ucp container;
    if (!file || !container.Open(std::move(file))) {
        LOG_INFO(Lib_NpTrophy2, "No {}: only the console's own events unlock its trophies", path);
        return {};
    }
    return ParseStatRules(ParseJson(container.Read("stats_definition.json")),
                          ParseJson(container.Read("stats_extraction.json")));
}

// The trophy sets' ids, in the order of their service labels.
std::vector<std::string> ReadNpCommIds() {
    const auto data = Mounts().ReadFile("/app0/sce_sys/trophy2/npbind.dat");
    NPBindFile file;
    if (!data || !file.Parse(*data)) {
        return {};
    }
    auto ids = file.GetNpCommIds();
    for (auto& id : ids) {
        id.resize(std::min(id.size(), id.find('\0')));
    }
    return ids;
}

UserTrophies& UserSet(s32 user_id, u32 service_label) {
    const auto [it, is_new] = g_users.try_emplace({user_id, service_label});
    auto& user = it->second;
    if (!is_new) {
        return user;
    }
    const auto& set = g_sets[service_label];
    user.file = UserManager::GetHomeDir(user_id) / "trophy2" / "nobackup" / "data" /
                (set.np_comm_id + ".json");
    json state;
    if (std::ifstream file{user.file}) {
        state = json::parse(file, nullptr, false);
        if (state.is_discarded()) {
            LOG_ERROR(Lib_NpTrophy2, "{} is broken: the user's trophies start again",
                      Common::FS::PathToUTF8String(user.file));
        }
    }
    for (const auto& entry : Member(state, "trophies")) {
        const auto id = IdOf(Member(entry, "id"));
        if (!id) {
            continue;
        }
        if (Member(entry, "unlocked") == true) {
            user.unlocked[*id] = NumberOf(Member(entry, "timestamp")).value_or(0);
        } else if (const auto progress = NumberOf(Member(entry, "progress"))) {
            user.progress[*id] = *progress;
        }
    }
    for (const auto& entry : Member(state, "udsStats")) {
        const auto id = NumberOf(Member(entry, "id"));
        const auto value = NumberOf(Member(entry, "value"));
        if (id && value) {
            user.max_stats[*id] = *value;
        }
    }
    LOG_INFO(Lib_NpTrophy2, "User {:#x} has {} of the {} trophies of {}", user_id,
             user.unlocked.size(), set.trophies.size(), set.np_comm_id);
    return user;
}

void Save(const TrophySet& set, const UserTrophies& user) {
    json trophies = json::array();
    for (const auto& trophy : set.trophies) {
        const auto unlocked = user.unlocked.find(trophy.id);
        json entry{{"id", trophy.id_text}, {"unlocked", unlocked != user.unlocked.end()}};
        if (unlocked != user.unlocked.end()) {
            entry["timestamp"] = unlocked->second;
        } else if (const auto it = user.progress.find(trophy.id); it != user.progress.end()) {
            entry["progress"] = it->second;
        }
        trophies.push_back(std::move(entry));
    }
    json stats = json::array();
    for (const auto& [id, value] : user.max_stats) {
        stats.push_back({{"id", id}, {"value", value}});
    }
    const json state{{"trophyNpCommId", set.np_comm_id},
                     {"trophySetVersion", set.version},
                     {"trophies", std::move(trophies)},
                     {"udsStats", std::move(stats)}};

    // Beside it first, so the emulator's end while it's written doesn't lose the trophies.
    auto temporary = user.file;
    temporary += ".tmp";
    std::error_code error;
    fs::create_directories(user.file.parent_path(), error);
    std::ofstream file{temporary, std::ios::trunc};
    file << state.dump(4);
    file.close();
    if (!file.fail()) {
        fs::rename(temporary, user.file, error);
    }
    if (file.fail() || error) {
        LOG_ERROR(Lib_NpTrophy2, "Can't write {}", Common::FS::PathToUTF8String(user.file));
    }
}

bool IsReached(const Trophy& trophy, u64 value) {
    if (!trophy.target) {
        return false;
    }
    const u64 target = *trophy.target;
    const auto& comparator = trophy.comparator;
    return comparator == "ge"   ? value >= target
           : comparator == "gt" ? value > target
           : comparator == "le" ? value <= target
           : comparator == "lt" ? value < target
           : comparator == "eq" ? value == target
           : comparator == "ne" ? value != target
                                : false;
}

// Adds the trophy to unlocked, and the platinum if it's the last that counts for it.
void Unlock(TrophySet& set, UserTrophies& user, s32 user_id, const Trophy& trophy,
            std::vector<UnlockedTrophy>& unlocked) {
    if (user.unlocked.contains(trophy.id)) {
        return;
    }
    using namespace std::chrono;
    user.unlocked[trophy.id] =
        duration_cast<seconds>(system_clock::now().time_since_epoch()).count();
    LOG_INFO(Lib_NpTrophy2, "User {:#x} unlocked trophy {} ({}): {}", user_id, trophy.id_text,
             trophy.grade, trophy.name);
    unlocked.push_back(
        {user_id, trophy.id, trophy.grade, trophy.name,
         set.container.Read(fmt::format("trop{:04}.png", trophy.id)).value_or(std::vector<u8>{})});

    const auto* platinum = set.Find(trophy.platinum_id);
    if (platinum != nullptr && platinum != &trophy &&
        std::ranges::all_of(set.trophies, [&](const Trophy& other) {
            return other.platinum_id != platinum->id || user.unlocked.contains(other.id);
        })) {
        Unlock(set, user, user_id, *platinum, unlocked);
    }
}

// The trophy one of the console's own events names, unless events can't unlock it: only the others
// unlock a platinum, and only its progress one that has it.
const Trophy* NamedTrophy(const TrophySet& set, std::string_view event, const Numbers& numbers) {
    const auto id = numbers.find("_trophy_id");
    // A negative one is a big one here.
    const auto* trophy = id != numbers.end() && id->second.value <= 0x7FFFFFFF
                             ? set.Find(static_cast<s32>(id->second.value))
                             : nullptr;
    if (trophy == nullptr || trophy->grade == PLATINUM ||
        trophy->progressive != (event == "_UpdateTrophyProgress")) {
        LOG_WARNING(Lib_NpTrophy2, "{} isn't for a trophy it can unlock", event);
        return nullptr;
    }
    return trophy;
}

} // namespace

void SetUnlockListener(UnlockListener listener) {
    std::scoped_lock lock{g_mutex};
    g_listener = std::move(listener);
}

void Load() {
    std::scoped_lock lock{g_mutex};
    g_sets.clear();
    g_users.clear();

    // Each container names its set.
    struct Found {
        std::string file_name;
        std::string np_comm_id;
        json conf;
        Ucp container;
    };
    std::vector<Found> found;
    const std::string folder = "/app0/sce_sys/trophy2/";
    if (const auto directory = Mounts().OpenDir(folder)) {
        Core::FileSys::DirEntry entry;
        while (directory->Next(entry)) {
            if (entry.is_directory || !entry.name.ends_with(".ucp")) {
                continue;
            }
            Found set;
            set.file_name = entry.name;
            auto file = Mounts().Open(folder + entry.name);
            if (!file || !set.container.Open(std::move(file))) {
                LOG_ERROR(Lib_NpTrophy2, "Can't open {}{}", folder, entry.name);
                continue;
            }
            set.conf = ParseJson(set.container.Read("tropconf.json"));
            set.np_comm_id = TextOr(Member(set.conf, "trophyNpCommId"));
            // It's the name of a file, too.
            if (set.np_comm_id.empty() || !std::ranges::all_of(set.np_comm_id, [](char c) {
                    return c == '_' || (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z');
                })) {
                LOG_ERROR(Lib_NpTrophy2, "{}{} has no usable tropconf.json", folder, entry.name);
                continue;
            }
            found.push_back(std::move(set));
        }
    }
    if (found.empty()) {
        LOG_INFO(Lib_NpTrophy2, "The game has no trophies");
        return;
    }
    std::ranges::sort(found, {}, &Found::file_name);

    auto ids = ReadNpCommIds();
    if (ids.empty()) {
        LOG_WARNING(Lib_NpTrophy2,
                    "No npbind.dat: the trophy sets are in the order of their names");
        for (const auto& set : found) {
            ids.push_back(set.np_comm_id);
        }
    }
    for (const auto& id : ids) {
        const auto service_label = static_cast<u32>(g_sets.size());
        auto& set = g_sets.emplace_back();
        const auto it = std::ranges::find(found, id, &Found::np_comm_id);
        if (it == found.end()) {
            LOG_WARNING(Lib_NpTrophy2, "There's no trophy set {}", id);
            continue;
        }
        set.np_comm_id = id;
        set.version = TextOr(Member(it->conf, "trophySetVersion"));
        set.trophies = ReadTrophies(it->container, it->conf, set.title);
        set.container = std::move(it->container);
        it->np_comm_id.clear();
        set.stat_rules = ReadStatRules(service_label);
        LOG_INFO(Lib_NpTrophy2, "Service label {}: {}, {} trophies, stats of {} events",
                 service_label, id, set.trophies.size(), set.stat_rules.size());
    }
}

void OnEvent(s32 user_id, u32 service_label, std::string_view event, const Numbers& numbers) {
    std::vector<UnlockedTrophy> unlocked;
    UnlockListener listener;
    {
        std::scoped_lock lock{g_mutex};
        if (service_label >= g_sets.size() || g_sets[service_label].trophies.empty()) {
            return;
        }
        auto& set = g_sets[service_label];
        auto& user = UserSet(user_id, service_label);
        bool changed = false;
        if (event == "_UnlockTrophy") {
            if (const auto* trophy = NamedTrophy(set, event, numbers)) {
                Unlock(set, user, user_id, *trophy, unlocked);
            }
        } else if (event == "_UpdateTrophyProgress") {
            const auto* trophy = NamedTrophy(set, event, numbers);
            const auto progress = numbers.find("_trophy_progress");
            if (trophy != nullptr && progress != numbers.end() && !progress->second.IsNegative() &&
                !user.unlocked.contains(trophy->id)) {
                // It only goes up.
                const u64 value = progress->second.value;
                const auto [it, is_new] = user.progress.try_emplace(trophy->id, value);
                changed = is_new || value > it->second;
                it->second = std::max(it->second, value);
                LOG_INFO(Lib_NpTrophy2, "User {:#x} is at {} of {} for trophy {}", user_id,
                         it->second, trophy->target.value_or(0), trophy->id_text);
                if (trophy->target && it->second >= *trophy->target) {
                    Unlock(set, user, user_id, *trophy, unlocked);
                }
            }
        } else {
            const auto before = user.max_stats;
            for (const auto& [id, value] :
                 ApplyStatRules(set.stat_rules, event, numbers, user.max_stats)) {
                LOG_DEBUG(Lib_NpTrophy2, "User {:#x}'s stat {} is {}", user_id, id, value);
                for (const auto& trophy : set.trophies) {
                    if (trophy.stat_id == id && trophy.grade != PLATINUM &&
                        IsReached(trophy, value)) {
                        Unlock(set, user, user_id, trophy, unlocked);
                    }
                }
            }
            changed = user.max_stats != before;
        }
        if (changed || !unlocked.empty()) {
            Save(set, user);
        }
        listener = g_listener;
    }
    for (const auto& trophy : unlocked) {
        NpTrophy2::OnTrophyUnlocked(user_id, service_label, trophy.trophy_id);
        if (listener) {
            listener(trophy);
        }
    }
}

std::optional<SetInfo> GetSetInfo(s32 user_id, u32 service_label) {
    std::scoped_lock lock{g_mutex};
    if (service_label >= g_sets.size() || g_sets[service_label].trophies.empty()) {
        return std::nullopt;
    }
    const auto& set = g_sets[service_label];
    const auto& user = UserSet(user_id, service_label);
    const auto count = [](GradeCounts& counts, char grade) {
        counts.total++;
        (grade == PLATINUM ? counts.platinum
         : grade == 'G'    ? counts.gold
         : grade == 'S'    ? counts.silver
                           : counts.bronze)++;
    };
    SetInfo info{.title = set.title, .num_groups = 0, .trophies = {}, .unlocked = {}};
    std::set<s32> groups;
    for (const auto& trophy : set.trophies) {
        count(info.trophies, trophy.grade);
        if (user.unlocked.contains(trophy.id)) {
            count(info.unlocked, trophy.grade);
        }
        if (trophy.group_id >= 0) {
            groups.insert(trophy.group_id);
        }
    }
    info.num_groups = static_cast<u32>(groups.size());
    return info;
}

std::optional<TrophyInfo> GetTrophyInfo(s32 user_id, u32 service_label, s32 trophy_id) {
    std::scoped_lock lock{g_mutex};
    const auto* trophy =
        service_label < g_sets.size() ? g_sets[service_label].Find(trophy_id) : nullptr;
    if (trophy == nullptr) {
        return std::nullopt;
    }
    const auto& user = UserSet(user_id, service_label);
    TrophyInfo info{
        .grade = trophy->grade,
        .group_id = trophy->group_id,
        .hidden = trophy->hidden,
        .has_reward = trophy->has_reward,
        .name = trophy->name,
        .description = trophy->description,
        .reward = trophy->reward,
        .target = trophy->progressive ? trophy->target : std::nullopt,
        .progress = 0,
        .unlock_time = {},
    };
    if (const auto it = user.unlocked.find(trophy_id); it != user.unlocked.end()) {
        info.unlock_time = it->second;
        info.progress = info.target.value_or(0);
    } else if (const auto progress = user.progress.find(trophy_id);
               progress != user.progress.end()) {
        info.progress = progress->second;
    }
    return info;
}

std::vector<s32> GetTrophyIds(u32 service_label) {
    std::scoped_lock lock{g_mutex};
    std::vector<s32> ids;
    if (service_label < g_sets.size()) {
        for (const auto& trophy : g_sets[service_label].trophies) {
            ids.push_back(trophy.id);
        }
    }
    return ids;
}

void Reset() {
    std::scoped_lock lock{g_mutex};
    g_sets.clear();
    g_users.clear();
}

} // namespace Libraries::Np::Trophies
