// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "common/path_util.h"
#include "common/singleton.h"
#include "core/emulator_settings.h"
#include "core/file_format/npbind.h"
#include "core/file_format/ucp.h"
#include "core/file_sys/fs.h"
#include "core/libraries/libs.h"
#include "core/libraries/np/np_error.h"
#include "core/libraries/np/np_manager.h"
#include "core/libraries/np/np_trophy2.h"
#include "core/libraries/np/np_universal_data_system.h"
#include "core/libraries/np/trophies.h"
#include "core/libraries/np/trophy_rules.h"
#include "core/user_settings.h"

using namespace Libraries::Np::Trophies;
namespace Uds = Libraries::Np::NpUniversalDataSystem;
namespace fs = std::filesystem;
using nlohmann::json;
using Type = Number::Type;
using Files = std::vector<std::pair<std::string, std::string>>;

namespace {

void Write(const fs::path& path, std::string_view data) {
    fs::create_directories(path.parent_path());
    std::ofstream{path, std::ios::binary} << data;
}

std::string ReadHost(const fs::path& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}

template <typename T>
std::string Bytes(const T& object) {
    return {reinterpret_cast<const char*>(&object), sizeof(object)};
}

std::string Container(const Files& files) {
    UcpHeader header{};
    header.magic = UCP_MAGIC;
    header.version = 1;
    header.num_files = static_cast<u32>(files.size());
    header.toc_offset = 0x40;
    u64 offset = 0x60 + files.size() * sizeof(UcpTocEntry);
    std::string toc(0x20, '\0');
    std::string data;
    for (const auto& [name, contents] : files) {
        UcpTocEntry entry{};
        std::copy_n(name.data(), std::min(name.size(), sizeof(entry.name)), entry.name);
        entry.offset = offset + data.size();
        entry.size = contents.size();
        toc += Bytes(entry);
        data += contents;
    }
    header.file_size = offset + data.size();
    return Bytes(header) + std::string(0x10, '\0') + toc + data;
}

u16_be Swap(u16 value) {
    u16_be swapped{};
    swapped = value;
    return swapped;
}

std::string NpBind(const std::vector<std::string>& ids) {
    NpBindHeader header{};
    header.magic = NPBIND_MAGIC;
    header.version = 1;
    header.num_entries = ids.size();
    std::string data = Bytes(header);
    const auto add = [&](u16 type, std::string value) {
        const u16_be tag[] = {Swap(type), Swap(static_cast<u16>(value.size()))};
        data += Bytes(tag) + value;
    };
    for (const auto& id : ids) {
        add(0x10, id);
        add(0x11, std::string(12, '\0'));
        add(0x12, std::string(176, '\0'));
        add(0x13, std::string(16, '\0'));
        data += std::string(0x98, '\0');
    }
    return data + std::string(20, '\0');
}

// Two trophies that count for the platinum, one by its progress, one by a stat, and one more.
const std::string CONF = R"({
    "trophyNpCommId": "NPWR11111_00", "trophySetVersion": "01.00", "defaultLanguage": "en-GB",
    "trophies": [
        {"id": "0000", "grade": "P"},
        {"id": "0001", "grade": "G", "platinumTrophyId": "0000"},
        {"id": "0002", "grade": "S", "platinumTrophyId": "0000", "unlockCondition":
            {"progressive": true, "targetValue": "10", "comparator": "ge", "udsStatId": "2"}},
        {"id": 3, "grade": "B", "unlockCondition": {"udsStatId": "7", "targetValue": 5}},
        {"id": "0004", "unlockCondition": {"udsStatId": "8", "targetValue": "-1"}},
        {"id": "0001", "grade": "B"}, {"id": "4294967303"}, {"id": "x"}, {"id": "-1"}, {}
    ]})";

std::string Texts(std::string_view language) {
    json texts;
    texts["metadata"]["trophyMetadata"] = {
        {{"id", "0000"}, {"name", "All of them"}},
        {{"id", "0001"}, {"name", "One in " + std::string(language)}},
        {{"id", "0099"}, {"name", "No such trophy"}},
    };
    return texts.dump();
}

class TrophyTest : public ::testing::Test {
protected:
    void SetUp() override {
        root = fs::temp_directory_path() / "shadps5_trophy_test" /
               ::testing::UnitTest::GetInstance()->current_test_info()->name();
        fs::remove_all(root);
        fs::create_directories(root / "home");
        fs::create_directories(trophy2());
        saved_home = Common::FS::GetUserPath(Common::FS::PathType::HomeDir);
        Common::FS::SetUserPath(Common::FS::PathType::HomeDir, root / "home");
        EmulatorSettingsImpl::SetInstance(std::make_shared<EmulatorSettingsImpl>());
        UserSettingsImpl::SetInstance(std::make_shared<UserSettingsImpl>());
        UserManagement.GetUsers() = UserManagement.CreateDefaultUsers();
        for (s32 player : {1, 2}) {
            UserManagement.LoginUser(UserManagement.GetUserByPlayerIndex(player), player);
        }
        user = UserManagement.GetUserByPlayerIndex(1)->user_id;
        other_user = UserManagement.GetUserByPlayerIndex(2)->user_id;
        Common::Singleton<Core::FileSys::MntPoints>::Instance()->Mount(root / "game", "/app0",
                                                                       true);
        SetUnlockListener([this](const UnlockedTrophy& trophy) { unlocked.push_back(trophy); });
        Write(trophy2() / "npbind.dat", NpBind({"NPWR11111_00"}));
        Write(trophy2() / "trophy00.ucp", Container({{"tropconf.json", CONF},
                                                     {"tropmeta_en-GB.json", Texts("British")},
                                                     {"tropmeta_fr-FR.json", Texts("French")},
                                                     {"trop0001.png", "picture"}}));
    }

    void TearDown() override {
        Reset();
        Uds::Reset();
        SetUnlockListener(nullptr);
        Common::Singleton<Core::FileSys::MntPoints>::Instance()->UnmountAll();
        for (s32 player : {1, 2}) {
            UserManagement.LogoutUser(UserManagement.GetUserByPlayerIndex(player));
        }
        UserSettingsImpl::SetInstance(nullptr);
        EmulatorSettingsImpl::SetInstance(nullptr);
        Common::FS::SetUserPath(Common::FS::PathType::HomeDir, saved_home);
        fs::remove_all(root);
    }

    fs::path trophy2() const {
        return root / "game" / "sce_sys" / "trophy2";
    }
    fs::path StateFile(s32 user_id, const std::string& id = "NPWR11111_00") const {
        return UserManager::GetHomeDir(user_id) / "trophy2" / "nobackup" / "data" / (id + ".json");
    }

    // The ids of the trophies an event unlocks.
    std::vector<s32> Post(std::string_view event, const Numbers& numbers, u32 label = 0,
                          s32 user_id = 0) {
        unlocked.clear();
        OnEvent(user_id != 0 ? user_id : user, label, event, numbers);
        std::vector<s32> ids;
        for (const auto& trophy : unlocked) {
            ids.push_back(trophy.trophy_id);
        }
        return ids;
    }
    std::vector<s32> UnlockEvent(u64 id, Type type = Type::Int32) {
        return Post("_UnlockTrophy", {{"_trophy_id", {type, id}}});
    }
    std::vector<s32> Progress(u64 id, u64 value) {
        return Post("_UpdateTrophyProgress", {{"_trophy_id", {Type::Int32, id}},
                                              {"_trophy_progress", {Type::Int32, value}}});
    }

    using Ids = std::vector<s32>;
    fs::path root;
    fs::path saved_home;
    s32 user{};
    s32 other_user{};
    std::vector<UnlockedTrophy> unlocked;
};

} // namespace

// Through the calls a game makes.
TEST_F(TrophyTest, UnlockedByAnEventTheGamePosts) {
    Load();
    const Uds::ProsperoNpUniversalDataSystemInitParam param{sizeof(param), 0x20000};
    ASSERT_EQ(Uds::sceNpUniversalDataSystemInitialize(&param), PROSPERO_OK);
    s32 context = 0;
    s32 handle = 0;
    ASSERT_EQ(Uds::sceNpUniversalDataSystemCreateContext(&context, user, 0, 0), PROSPERO_OK);
    ASSERT_EQ(Uds::sceNpUniversalDataSystemCreateHandle(&handle), PROSPERO_OK);
    Uds::ProsperoNpUniversalDataSystemEvent* event = nullptr;
    Uds::ProsperoNpUniversalDataSystemEventPropertyObject* properties = nullptr;
    ASSERT_EQ(
        Uds::sceNpUniversalDataSystemCreateEvent("_UnlockTrophy", nullptr, &event, &properties),
        PROSPERO_OK);
    ASSERT_EQ(Uds::sceNpUniversalDataSystemEventPropertyObjectSetString(properties, "a", "b"),
              PROSPERO_OK);
    ASSERT_EQ(Uds::sceNpUniversalDataSystemEventPropertyObjectSetInt32(properties, "_trophy_id", 1),
              PROSPERO_OK);
    // Not while the context isn't registered.
    EXPECT_NE(Uds::sceNpUniversalDataSystemPostEvent(context, handle, event, 0), PROSPERO_OK);
    EXPECT_TRUE(unlocked.empty());
    ASSERT_EQ(Uds::sceNpUniversalDataSystemRegisterContext(context, handle, 0), PROSPERO_OK);
    EXPECT_EQ(Uds::sceNpUniversalDataSystemPostEvent(context, handle, event, 0), PROSPERO_OK);
    ASSERT_EQ(unlocked.size(), 1u);
    EXPECT_EQ(unlocked[0].user_id, user);
    EXPECT_EQ(unlocked[0].trophy_id, 1);
    EXPECT_EQ(unlocked[0].grade, 'G');
    EXPECT_EQ(unlocked[0].name, "One in British");
    EXPECT_EQ(std::string(unlocked[0].icon.begin(), unlocked[0].icon.end()), "picture");
    // Once.
    EXPECT_EQ(Uds::sceNpUniversalDataSystemPostEvent(context, handle, event, 0), PROSPERO_OK);
    EXPECT_EQ(unlocked.size(), 1u);
}

TEST_F(TrophyTest, UnlockEvents) {
    EXPECT_EQ(UnlockEvent(1), Ids{}) << "not loaded";
    Load();
    EXPECT_EQ(UnlockEvent(0), Ids{}) << "the platinum";
    EXPECT_EQ(UnlockEvent(2), Ids{}) << "it has its progress";
    EXPECT_EQ(UnlockEvent(9), Ids{}) << "there's none";
    EXPECT_EQ(UnlockEvent(0x100000001, Type::UInt64), Ids{});
    EXPECT_EQ(UnlockEvent(static_cast<u64>(-1)), Ids{});
    EXPECT_EQ(Post("_UnlockTrophy", {}), Ids{});
    EXPECT_EQ(Post("_UnlockTrophy", {{"_trophy_id", {Type::Int32, 1}}}, 1), Ids{});
    EXPECT_EQ(Post("unlockTrophy", {{"_trophy_id", {Type::Int32, 1}}}), Ids{});
    EXPECT_FALSE(fs::exists(StateFile(user)));

    EXPECT_EQ(UnlockEvent(3, Type::UInt64), Ids{3});
    EXPECT_EQ(unlocked[0].name, "Trophy 0003");
    EXPECT_TRUE(unlocked[0].icon.empty());
    EXPECT_EQ(UnlockEvent(3), Ids{});
    EXPECT_EQ(UnlockEvent(4), Ids{4});
    EXPECT_EQ(unlocked[0].grade, 'B') << "it has none";
    EXPECT_EQ(UnlockEvent(1), Ids{1});
    // The last for the platinum.
    EXPECT_EQ(Progress(2, 10), (Ids{2, 0}));
    EXPECT_EQ(unlocked[1].grade, 'P');
    EXPECT_EQ(unlocked[1].name, "All of them");
}

TEST_F(TrophyTest, Progress) {
    Load();
    EXPECT_EQ(Progress(1, 10), Ids{}) << "it has none";
    EXPECT_EQ(Progress(2, 9), Ids{});
    const auto saved = [&] { return json::parse(ReadHost(StateFile(user)))["trophies"][2]; };
    EXPECT_EQ(saved()["progress"], 9);
    EXPECT_EQ(Progress(2, 3), Ids{});
    EXPECT_EQ(Progress(2, static_cast<u64>(-1)), Ids{});
    EXPECT_EQ(Post("_UpdateTrophyProgress", {{"_trophy_id", {Type::Int32, 2}}}), Ids{});
    EXPECT_EQ(UnlockEvent(3), Ids{3});
    EXPECT_EQ(saved()["progress"], 9) << "it only goes up";
    // It's there the next time.
    Load();
    EXPECT_EQ(Progress(2, 8), Ids{});
    EXPECT_EQ(saved()["progress"], 9);
    EXPECT_EQ(Progress(2, 11), Ids{2});
    EXPECT_EQ(saved()["unlocked"], true);
    EXPECT_FALSE(saved().contains("progress"));
    EXPECT_EQ(Progress(2, 12), Ids{});
}

TEST_F(TrophyTest, EachUserHasTheirOwn) {
    Load();
    EXPECT_EQ(UnlockEvent(1), Ids{1});
    EXPECT_FALSE(fs::exists(StateFile(other_user)));
    EXPECT_EQ(Post("_UnlockTrophy", {{"_trophy_id", {Type::Int32, 1}}}, 0, other_user), Ids{1});
    EXPECT_EQ(unlocked[0].user_id, other_user);

    const auto state = json::parse(ReadHost(StateFile(user)));
    EXPECT_EQ(state["trophyNpCommId"], "NPWR11111_00");
    EXPECT_EQ(state["trophySetVersion"], "01.00");
    ASSERT_EQ(state["trophies"].size(), 5u);
    EXPECT_EQ(state["trophies"][0], json::parse(R"({"id":"0000","unlocked":false})"));
    EXPECT_EQ(state["trophies"][1]["id"], "0001");
    EXPECT_EQ(state["trophies"][1]["unlocked"], true);
    EXPECT_GT(state["trophies"][1]["timestamp"], 1'700'000'000);
    EXPECT_LT(state["trophies"][1]["timestamp"], 100'000'000'000) << "seconds";
    EXPECT_FALSE(fs::exists(StateFile(user).concat(".tmp")));

    // Still unlocked the next time, at the time it was.
    Reset();
    Load();
    EXPECT_EQ(UnlockEvent(1), Ids{});
    EXPECT_EQ(UnlockEvent(3), Ids{3});
    EXPECT_EQ(json::parse(ReadHost(StateFile(user)))["trophies"][1], state["trophies"][1]);

    // A broken file starts again.
    Write(StateFile(user), "{\"trophies\": [");
    Load();
    EXPECT_EQ(UnlockEvent(1), Ids{1});
    // As does one of anything else.
    Write(StateFile(user), R"([1])");
    Load();
    EXPECT_EQ(UnlockEvent(1), Ids{1});
    Write(StateFile(user), R"({"trophies":[1,{"id":"0001"},{"id":"0044","unlocked":true}],
                               "udsStats":[1,{}]})");
    Load();
    EXPECT_EQ(UnlockEvent(1), Ids{1});
}

TEST_F(TrophyTest, Texts) {
    // French is there, and Italian isn't: those of the set's own language.
    for (const auto& [language, name] :
         {std::pair{2, "One in French"}, {5, "One in British"}, {-1, "One in British"}}) {
        EmulatorSettings.SetConsoleLanguage(language);
        fs::remove(StateFile(user));
        Load();
        ASSERT_EQ(UnlockEvent(1), Ids{1});
        EXPECT_EQ(unlocked[0].name, name);
    }
}

// The service labels are npbind.dat's order, whatever the containers' names are.
TEST_F(TrophyTest, ServiceLabels) {
    const std::string other = R"({"trophyNpCommId":"NPWR22222_00","trophies":[{"id":"0005"}]})";
    Write(trophy2() / "trophy01.ucp", Container({{"tropconf.json", other}}));
    Write(trophy2() / "trophy02.ucp", "not a container");
    Write(trophy2() / "trophy03.ucp", Container({{"tropmeta_en-US.json", "{}"}}));
    Write(trophy2() / "trophy04.ucp",
          Container({{"tropconf.json", R"({"trophyNpCommId":"../NPWR","trophies":[{"id":1}]})"}}));
    Write(trophy2() / "notes.txt", "");
    const auto post = [&](u32 label, u64 id) {
        return Post("_UnlockTrophy", {{"_trophy_id", {Type::Int32, id}}}, label);
    };
    Write(trophy2() / "npbind.dat", NpBind({"NPWR22222_00", "NPWR33333_00", "NPWR11111_00"}));
    Load();
    EXPECT_EQ(post(0, 5), Ids{5});
    EXPECT_TRUE(fs::exists(StateFile(user, "NPWR22222_00")));
    EXPECT_EQ(post(1, 1), Ids{});
    EXPECT_EQ(post(2, 1), Ids{1});
    EXPECT_EQ(post(3, 1), Ids{});

    // Without it, that of the names.
    fs::remove(trophy2() / "npbind.dat");
    Load();
    EXPECT_EQ(post(0, 3), Ids{3});
    EXPECT_EQ(post(1, 5), Ids{}) << "already";
    EXPECT_EQ(post(2, 1), Ids{});

    // And with no trophies at all. The sets keep their containers open, and Windows doesn't delete
    // open files.
    Reset();
    fs::remove_all(trophy2());
    Load();
    EXPECT_EQ(post(0, 3), Ids{});
}

TEST_F(TrophyTest, UnlockedByStats) {
    const std::string definition = R"({"statDefinitionArray":[
        {"statId":"7","dataType":"uint32","aggregation":"max","initialValue":"1"},
        {"statId":"9","dataType":"uint64","aggregation":"latest"},
        {"statId":"8","dataType":"uint64","aggregation":"latest"}]})";
    const std::string extraction = R"({"statsExtractionRuleArray":[
        {"condition":{"eventName":"jump"},
         "action":{"input":"$.height","output":{"statId":"7"}}},
        {"condition":{"eventName":"jump"},
         "action":{"input":"$.bad","output":{"statId":"8"}}},
        {"condition":{"eventName":"walk"},
         "action":{"input":"$.steps","output":{"statId":"9"}}}]})";
    Write(
        root / "game" / "sce_sys" / "uds" / "uds00.ucp",
        Container({{"stats_definition.json", definition}, {"stats_extraction.json", extraction}}));
    const auto jump = [&](u64 height) {
        return Post("jump", {{"height", {Type::UInt32, height}}});
    };
    Load();
    EXPECT_EQ(jump(4), Ids{});
    EXPECT_EQ(json::parse(ReadHost(StateFile(user)))["udsStats"],
              json::parse(R"([{"id":7,"value":4}])"));
    // It's kept for the next time.
    Load();
    EXPECT_EQ(jump(2), Ids{});
    EXPECT_EQ(UnlockEvent(1), Ids{1});
    EXPECT_EQ(json::parse(ReadHost(StateFile(user)))["udsStats"],
              json::parse(R"([{"id":7,"value":4}])"));
    EXPECT_EQ(Post("jump", {{"bad", {Type::UInt64, 100}}}), Ids{}) << "a bad target";
    EXPECT_EQ(jump(5), Ids{3});
    EXPECT_EQ(jump(6), Ids{});

    // Without a target or a comparator, it's 1 or more.
    Write(trophy2() / "trophy00.ucp",
          Container({{"tropconf.json", R"({"trophyNpCommId":"NPWR11111_00","trophies":[
              {"id":"0001","unlockCondition":{"udsStatId":"9"}}]})"}}));
    fs::remove(StateFile(user));
    Load();
    const auto walk = [&](u64 steps) { return Post("walk", {{"steps", {Type::UInt64, steps}}}); };
    EXPECT_EQ(walk(0), Ids{});
    EXPECT_EQ(walk(1), Ids{1});

    // Each comparator, with a stat that's the last value.
    const auto with = [&](const char* comparator, u64 value) {
        json conf = json::parse(R"({"trophyNpCommId":"NPWR11111_00","trophies":[
            {"id":"0000","grade":"P","unlockCondition":{"udsStatId":"9","targetValue":"5"}},
            {"id":"0001","unlockCondition":{"udsStatId":"9","targetValue":"5"}}]})");
        conf["trophies"][1]["unlockCondition"]["comparator"] = comparator;
        Write(trophy2() / "trophy00.ucp", Container({{"tropconf.json", conf.dump()}}));
        fs::remove(StateFile(user));
        Load();
        return walk(value) == Ids{1};
    };
    const std::pair<const char*, std::array<bool, 3>> comparators[] = {
        {"ge", {false, true, true}},  {"gt", {false, false, true}}, {"le", {true, true, false}},
        {"lt", {true, false, false}}, {"eq", {false, true, false}}, {"ne", {true, false, true}},
        {"??", {false, false, false}}};
    for (const auto& [comparator, results] : comparators) {
        for (u64 i = 0; i < 3; i++) {
            EXPECT_EQ(with(comparator, 4 + i), results[i]) << comparator << ' ' << 4 + i;
        }
    }
}

TEST(TrophyRules, WhatIsSupported) {
    const auto rules = [](const json& changes, const json& rule_changes = json::object()) {
        json stat = json::parse(R"({"statId":1,"dataType":"uint64","aggregation":"max"})");
        json rule = json::parse(R"({"condition":{"eventName":"event"},
                                    "action":{"input":"$.a_1","output":{"statId":"1"}}})");
        stat.merge_patch(changes);
        rule.merge_patch(rule_changes);
        const auto parsed = ParseStatRules({{"statDefinitionArray", json::array({stat})}},
                                           {{"statsExtractionRuleArray", json::array({rule})}});
        const auto it = parsed.find("event");
        return it != parsed.end() ? it->second : std::vector<StatRule>{};
    };
    const auto parse = [](const char* text) { return json::parse(text); };
    const auto plain = rules(json::object());
    ASSERT_EQ(plain.size(), 1u);
    EXPECT_EQ(plain[0].stat_id, 1u);
    EXPECT_EQ(plain[0].property, "a_1");
    EXPECT_EQ(plain[0].type, Type::UInt64);
    EXPECT_TRUE(plain[0].is_max);
    EXPECT_EQ(plain[0].initial_value, 0u);
    EXPECT_FALSE(rules({{"aggregation", "latest"}}).at(0).is_max);
    EXPECT_EQ(rules({{"dataType", "uint32"}, {"maxValue", "4294967295"}}).at(0).type, Type::UInt32);
    EXPECT_EQ(rules(parse(R"({"dataType":"int64","minValue":0,"maxValue":"9223372036854775807"})"))
                  .at(0)
                  .type,
              Type::Int64);
    EXPECT_EQ(rules({{"initialValue", "12"}}).at(0).initial_value, 12u);

    for (const char* changes :
         {R"({"statId":null})", R"({"statId":"x"})", R"({"statId":"1x"})", R"({"statId":-1})",
          R"({"statId":2})", R"({"aggregation":"sum"})", R"({"aggregation":null})",
          R"({"dataType":"string"})", R"({"dataType":"int64"})",
          R"({"dataType":"int64","minValue":0,"aggregation":"latest"})", R"({"minValue":1})",
          R"({"maxValue":100})", R"({"initialValue":"x"})",
          R"({"dataType":"uint32","initialValue":4294967296})"}) {
        EXPECT_TRUE(rules(parse(changes)).empty()) << changes;
    }
    for (const char* changes :
         {R"({"condition":{"eventName":1}})", R"({"condition":{"level":2}})", R"({"action":null})",
          R"({"action":{"input":"a_1"}})", R"({"action":{"input":"$."}})",
          R"({"action":{"input":"$.a.b"}})", R"({"action":{"input":3}})",
          R"({"action":{"output":{"statId":"9"}}})", R"({"action":{"output":null}})"}) {
        EXPECT_TRUE(rules(json::object(), parse(changes)).empty()) << changes;
    }
    EXPECT_TRUE(ParseStatRules(json{}, json{}).empty());
    EXPECT_TRUE(ParseStatRules(json::parse("{", nullptr, false), json::array({1})).empty());
}

TEST(TrophyRules, Applying) {
    const StatRules rules{{"event",
                           {{1, "a", Type::UInt64, true, 10},
                            {2, "b", Type::UInt32, false, 0},
                            {3, "c", Type::Int64, true, 0}}}};
    Stats kept;
    using Moved = Stats;
    EXPECT_EQ(ApplyStatRules(rules, "other", {{"a", {Type::UInt64, 50}}}, kept), Moved{});
    // Set as another type, or a negative number, it isn't the stat's.
    EXPECT_EQ(ApplyStatRules(rules, "event",
                             {{"a", {Type::Int64, 50}}, {"c", {Type::Int64, static_cast<u64>(-5)}}},
                             kept),
              Moved{});
    EXPECT_TRUE(kept.empty());
    EXPECT_EQ(ApplyStatRules(rules, "event", {{"a", {Type::UInt64, 5}}}, kept), (Moved{{1, 10}}));
    EXPECT_EQ(
        ApplyStatRules(rules, "event", {{"a", {Type::UInt64, 50}}, {"b", {Type::UInt32, 9}}}, kept),
        (Moved{{1, 50}, {2, 9}}));
    EXPECT_EQ(
        ApplyStatRules(rules, "event", {{"a", {Type::UInt64, 20}}, {"b", {Type::UInt32, 3}}}, kept),
        (Moved{{1, 50}, {2, 3}}));
    EXPECT_EQ(ApplyStatRules(rules, "event", {{"c", {Type::Int64, 7}}}, kept), (Moved{{3, 7}}));
    EXPECT_EQ(kept, (Stats{{1, 50}, {3, 7}}));
}

TEST_F(TrophyTest, Containers) {
    auto* mounts = Common::Singleton<Core::FileSys::MntPoints>::Instance();
    const auto open = [&](Ucp& ucp, const std::string& data) {
        Write(root / "game" / "a.ucp", data);
        return ucp.Open(mounts->Open("/app0/a.ucp"));
    };
    const std::string longest(0x20, 'n');
    const auto good = Container({{"one", "first"}, {"empty", ""}, {longest, "last"}});
    Ucp ucp;
    ASSERT_TRUE(open(ucp, good));
    ASSERT_EQ(ucp.GetEntries().size(), 3u);
    const auto read = [&](std::string_view name) {
        const auto data = ucp.Read(name);
        return data ? std::string(data->begin(), data->end()) : "none";
    };
    EXPECT_EQ(read(longest), "last");
    EXPECT_EQ(read("one"), "first");
    EXPECT_EQ(read("empty"), "");
    EXPECT_EQ(read("two"), "none");

    // Its last file's end isn't there.
    ASSERT_TRUE(open(ucp, good.substr(0, good.size() - 1)));
    EXPECT_EQ(ucp.GetEntries().size(), 2u);
    EXPECT_EQ(read(longest), "none");
    // Nor are the names, or the header.
    EXPECT_FALSE(open(ucp, good.substr(0, 0x60 + 0x40 * 3 - 1)));
    EXPECT_TRUE(ucp.GetEntries().empty());
    EXPECT_FALSE(open(ucp, good.substr(0, 0x2F)));
    EXPECT_FALSE(open(ucp, 'x' + good));
    auto other_magic = good;
    other_magic[0] = 'x';
    EXPECT_FALSE(open(ucp, other_magic));
    auto many_files = good;
    many_files[0x10] = '\x7F';
    EXPECT_FALSE(open(ucp, many_files));
    auto far_toc = good;
    far_toc[0x14] = '\x7F';
    EXPECT_FALSE(open(ucp, far_toc));
}

// What //Void Terrarium++ asks as it starts.
TEST_F(TrophyTest, WhatAGameAsksOfThem) {
    namespace Trophy2 = Libraries::Np::NpTrophy2;
    using Trophy2::ProsperoNpTrophy2Grade;
    using Trophy2::ProsperoNpTrophy2ProgressType;
    auto conf = json::parse(CONF);
    conf["trophies"][1]["hidden"] = true;
    conf["trophies"][1]["hasReward"] = true;
    conf["trophies"][3]["groupId"] = "0001";
    conf["trophies"][4]["groupId"] = "0002";
    conf["trophies"][2]["groupId"] = "0001";
    json texts;
    // A last character that would be cut in two.
    const std::string long_name = std::string(126, 'n') + "\xC3\xA9" + "and more";
    texts["metadata"]["titleMetadata"]["name"] = "The game";
    texts["metadata"]["trophyMetadata"] = {
        {{"id", "0001"}, {"name", "One"}, {"detail", "Do it"}, {"reward", "A hat"}},
        {{"id", "0002"}, {"name", long_name}}};
    Write(trophy2() / "trophy00.ucp",
          Container({{"tropconf.json", conf.dump()}, {"tropmeta_en-GB.json", texts.dump()}}));
    Load();
    Trophy2::Reset();

    s32 context = 0;
    s32 other = 0;
    s32 handle = 0;
    ASSERT_EQ(Trophy2::sceNpTrophy2CreateContext(&context, user, 0, 0), PROSPERO_OK);
    ASSERT_EQ(Trophy2::sceNpTrophy2CreateContext(&other, user, 1, 0), PROSPERO_OK);
    ASSERT_EQ(Trophy2::sceNpTrophy2CreateHandle(&handle), PROSPERO_OK);
    Trophy2::ProsperoNpTrophy2GameDetails game{};
    Trophy2::ProsperoNpTrophy2GameData game_data{};
    Trophy2::ProsperoNpTrophy2Details details{};
    Trophy2::ProsperoNpTrophy2Data data{};
    constexpr s32 BAD_CONTEXT = PROSPERO_NP_TROPHY2_ERROR_INVALID_CONTEXT;
    constexpr s32 BAD_HANDLE = PROSPERO_NP_TROPHY2_ERROR_INVALID_HANDLE;
    constexpr s32 BAD_ARGUMENT = PROSPERO_NP_TROPHY2_ERROR_INVALID_ARGUMENT;
    constexpr s32 BAD_ID = PROSPERO_NP_TROPHY2_ERROR_INVALID_TROPHY_ID;
    constexpr s32 NOT_REGISTERED = PROSPERO_NP_TROPHY2_ERROR_NOT_REGISTERED;

    using Trophy2::sceNpTrophy2GetGameInfo;
    using Trophy2::sceNpTrophy2GetTrophyInfo;
    using Trophy2::sceNpTrophy2RegisterContext;
    EXPECT_EQ(sceNpTrophy2GetGameInfo(context, handle, &game, nullptr), NOT_REGISTERED);
    EXPECT_EQ(sceNpTrophy2GetTrophyInfo(context, handle, 1, &details, nullptr), NOT_REGISTERED);
    EXPECT_EQ(sceNpTrophy2RegisterContext(-1, -1, 1), BAD_CONTEXT);
    EXPECT_EQ(sceNpTrophy2RegisterContext(context, -1, 1), BAD_HANDLE);
    EXPECT_EQ(sceNpTrophy2RegisterContext(77, 77, 1), BAD_ARGUMENT);
    EXPECT_EQ(sceNpTrophy2RegisterContext(77, 77, 0), BAD_HANDLE);
    EXPECT_EQ(sceNpTrophy2RegisterContext(77, handle, 0), BAD_CONTEXT);
    EXPECT_EQ(sceNpTrophy2RegisterContext(other, handle, 0),
              PROSPERO_NP_TROPHY2_ERROR_NP_BIND_DAT_NOT_FOUND)
        << "no such set";
    ASSERT_EQ(sceNpTrophy2RegisterContext(context, handle, 0), PROSPERO_OK);
    EXPECT_EQ(sceNpTrophy2RegisterContext(context, handle, 0),
              PROSPERO_NP_TROPHY2_ERROR_ALREADY_REGISTERED);

    EXPECT_EQ(sceNpTrophy2GetGameInfo(-1, -1, nullptr, nullptr), BAD_CONTEXT);
    EXPECT_EQ(sceNpTrophy2GetGameInfo(context, -1, nullptr, nullptr), BAD_HANDLE);
    EXPECT_EQ(sceNpTrophy2GetGameInfo(77, 77, nullptr, nullptr), BAD_ARGUMENT);
    EXPECT_EQ(sceNpTrophy2GetGameInfo(77, 77, &game, nullptr), BAD_HANDLE);
    EXPECT_EQ(sceNpTrophy2GetGameInfo(77, handle, &game, nullptr), BAD_CONTEXT);
    // As they're on the game's stack.
    std::memset(&game, 0x55, sizeof(game));
    std::memset(&game_data, 0x55, sizeof(game_data));
    ASSERT_EQ(sceNpTrophy2GetGameInfo(context, handle, &game, &game_data), PROSPERO_OK);
    EXPECT_STREQ(game.title, "The game");
    EXPECT_EQ(game.title[127], '\0');
    EXPECT_EQ(game.num_groups, 2u);
    EXPECT_EQ(game.num_trophies, 5u);
    EXPECT_EQ(game.num_platinum, 1u);
    EXPECT_EQ(game.num_gold, 1u);
    EXPECT_EQ(game.num_silver, 1u);
    EXPECT_EQ(game.num_bronze, 2u);
    EXPECT_EQ(game_data.unlocked_trophies, 0u);
    EXPECT_EQ(game_data.progress_percentage, 0u);

    const auto get = [&](s32 id) {
        std::memset(&details, 0x55, sizeof(details));
        std::memset(&data, 0x55, sizeof(data));
        return sceNpTrophy2GetTrophyInfo(context, handle, id, &details, &data);
    };
    ASSERT_EQ(get(1), PROSPERO_OK);
    EXPECT_EQ(details.trophy_id, 1);
    EXPECT_EQ(details.grade, ProsperoNpTrophy2Grade::Gold);
    EXPECT_EQ(details.group_id, -1);
    EXPECT_TRUE(details.hidden);
    EXPECT_TRUE(details.has_reward);
    EXPECT_EQ(details.target.type, ProsperoNpTrophy2ProgressType::None);
    EXPECT_STREQ(details.name, "One");
    EXPECT_STREQ(details.description, "Do it");
    EXPECT_STREQ(details.reward, "A hat");
    EXPECT_EQ(data.trophy_id, 1);
    EXPECT_FALSE(data.unlocked);
    EXPECT_EQ(data.timestamp, 0u);
    // Nothing of the stack's is left.
    EXPECT_EQ(details.reserved[1], 0);
    EXPECT_EQ(data.reserved[2], 0);

    // By its progress.
    Progress(2, 4);
    ASSERT_EQ(get(2), PROSPERO_OK);
    EXPECT_EQ(details.group_id, 1);
    EXPECT_FALSE(details.hidden);
    EXPECT_FALSE(details.has_reward);
    EXPECT_EQ(details.grade, ProsperoNpTrophy2Grade::Silver);
    EXPECT_EQ(details.target.type, ProsperoNpTrophy2ProgressType::UInt64);
    EXPECT_EQ(details.target.value, 10u);
    EXPECT_EQ(std::string(details.name), std::string(126, 'n')) << "a whole character less";
    EXPECT_EQ(data.progress.type, ProsperoNpTrophy2ProgressType::UInt64);
    EXPECT_EQ(data.progress.value, 4u);
    EXPECT_FALSE(data.unlocked);
    Progress(2, 12);
    ASSERT_EQ(get(2), PROSPERO_OK);
    EXPECT_TRUE(data.unlocked);
    EXPECT_EQ(data.progress.value, 10u);
    // 2026 to 2100, in microseconds since the year 1.
    EXPECT_GT(data.timestamp, 63'902'908'800'000'000u);
    EXPECT_LT(data.timestamp, 66'238'000'000'000'000u);

    // The gold too, and with it the platinum.
    UnlockEvent(1);
    ASSERT_EQ(sceNpTrophy2GetGameInfo(context, handle, nullptr, &game_data), PROSPERO_OK);
    EXPECT_EQ(game_data.unlocked_trophies, 3u);
    EXPECT_EQ(game_data.unlocked_platinum, 1u);
    EXPECT_EQ(game_data.unlocked_gold, 1u);
    EXPECT_EQ(game_data.unlocked_silver, 1u);
    EXPECT_EQ(game_data.unlocked_bronze, 0u);
    EXPECT_EQ(game_data.progress_percentage, 60u);
    ASSERT_EQ(get(0), PROSPERO_OK);
    EXPECT_EQ(details.grade, ProsperoNpTrophy2Grade::Platinum);
    ASSERT_EQ(get(3), PROSPERO_OK);
    EXPECT_EQ(details.grade, ProsperoNpTrophy2Grade::Bronze);
    EXPECT_EQ(details.target.type, ProsperoNpTrophy2ProgressType::None) << "a stat isn't progress";

    EXPECT_EQ(sceNpTrophy2GetTrophyInfo(-1, -1, -1, nullptr, nullptr), BAD_CONTEXT);
    EXPECT_EQ(sceNpTrophy2GetTrophyInfo(77, -1, -1, nullptr, nullptr), BAD_HANDLE);
    EXPECT_EQ(sceNpTrophy2GetTrophyInfo(77, 77, -1, nullptr, nullptr), BAD_ID);
    EXPECT_EQ(sceNpTrophy2GetTrophyInfo(77, 77, 1000, nullptr, nullptr), BAD_ID);
    EXPECT_EQ(sceNpTrophy2GetTrophyInfo(77, 77, 999, nullptr, nullptr), BAD_ARGUMENT);
    EXPECT_EQ(sceNpTrophy2GetTrophyInfo(77, 77, 999, &details, nullptr), BAD_HANDLE);
    EXPECT_EQ(get(999), BAD_ID);
    EXPECT_FALSE(GetTrophyInfo(user, 1, 1)) << "of no set";
    EXPECT_FALSE(GetSetInfo(user, 1));
    EXPECT_EQ(sceNpTrophy2GetTrophyInfo(context, handle, 1, nullptr, &data), PROSPERO_OK);
    EXPECT_EQ(sceNpTrophy2GetTrophyInfo(context, handle, 1, &details, nullptr), PROSPERO_OK);
    Trophy2::Reset();
}

TEST_F(TrophyTest, TheListOfThem) {
    namespace Trophy2 = Libraries::Np::NpTrophy2;
    using Trophy2::sceNpTrophy2GetTrophyInfoArray;
    Load();
    Trophy2::Reset();
    s32 context = 0;
    s32 handle = 0;
    ASSERT_EQ(Trophy2::sceNpTrophy2CreateContext(&context, user, 0, 0), PROSPERO_OK);
    ASSERT_EQ(Trophy2::sceNpTrophy2CreateHandle(&handle), PROSPERO_OK);
    std::vector<Trophy2::ProsperoNpTrophy2Details> details(6);
    std::vector<Trophy2::ProsperoNpTrophy2Data> data(6);
    u32 count = 77;
    const auto get = [&](u32 offset, u32 limit) {
        std::memset(details.data(), 0x55, details.size() * sizeof(details[0]));
        std::memset(data.data(), 0x55, data.size() * sizeof(data[0]));
        return sceNpTrophy2GetTrophyInfoArray(context, handle, offset, limit, details.data(),
                                              data.data(), &count);
    };
    EXPECT_EQ(get(0, 6), PROSPERO_NP_TROPHY2_ERROR_NOT_REGISTERED);
    EXPECT_EQ(count, 77u);
    ASSERT_EQ(Trophy2::sceNpTrophy2RegisterContext(context, handle, 0), PROSPERO_OK);
    UnlockEvent(1);

    constexpr s32 UNTOUCHED = 0x55555555;
    ASSERT_EQ(get(0, 6), PROSPERO_OK);
    ASSERT_EQ(count, 5u);
    for (s32 i = 0; i < 5; i++) {
        EXPECT_EQ(details[i].trophy_id, i);
        EXPECT_EQ(data[i].trophy_id, i);
        EXPECT_EQ(data[i].unlocked, i == 1);
    }
    EXPECT_STREQ(details[1].name, "One in British");
    EXPECT_EQ(details[5].trophy_id, UNTOUCHED);
    EXPECT_EQ(data[5].trophy_id, UNTOUCHED);

    // A part of them, at the start of the arrays.
    ASSERT_EQ(get(1, 2), PROSPERO_OK);
    EXPECT_EQ(count, 2u);
    EXPECT_EQ(details[0].trophy_id, 1);
    EXPECT_EQ(data[1].trophy_id, 2);
    EXPECT_EQ(details[2].trophy_id, UNTOUCHED);
    ASSERT_EQ(get(4, 6), PROSPERO_OK);
    EXPECT_EQ(count, 1u);
    EXPECT_EQ(details[0].trophy_id, 4);
    for (const auto& [offset, limit] : {std::pair{5u, 6u}, {0xFFFFFFFFu, 6u}, {0u, 0u}}) {
        ASSERT_EQ(get(offset, limit), PROSPERO_OK);
        EXPECT_EQ(count, 0u);
        EXPECT_EQ(details[0].trophy_id, UNTOUCHED);
    }

    // Either array on its own.
    EXPECT_EQ(
        sceNpTrophy2GetTrophyInfoArray(context, handle, 3, 1, details.data(), nullptr, &count),
        PROSPERO_OK);
    EXPECT_EQ(details[0].trophy_id, 3);
    EXPECT_EQ(sceNpTrophy2GetTrophyInfoArray(context, handle, 3, 1, nullptr, data.data(), &count),
              PROSPERO_OK);
    EXPECT_EQ(data[0].trophy_id, 3);

    const auto bad = [&](s32 a_context, s32 a_handle, auto* a_details, u32* a_count) {
        return sceNpTrophy2GetTrophyInfoArray(a_context, a_handle, 0, 1, a_details, nullptr,
                                              a_count);
    };
    decltype(details.data()) none = nullptr;
    EXPECT_EQ(bad(-1, -1, none, nullptr), PROSPERO_NP_TROPHY2_ERROR_INVALID_CONTEXT);
    EXPECT_EQ(bad(77, -1, none, nullptr), PROSPERO_NP_TROPHY2_ERROR_INVALID_HANDLE);
    EXPECT_EQ(bad(77, 77, none, &count), PROSPERO_NP_TROPHY2_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(bad(77, 77, details.data(), nullptr), PROSPERO_NP_TROPHY2_ERROR_INVALID_ARGUMENT);
    EXPECT_EQ(bad(77, 77, details.data(), &count), PROSPERO_NP_TROPHY2_ERROR_INVALID_HANDLE);
    EXPECT_EQ(bad(77, handle, details.data(), &count), PROSPERO_NP_TROPHY2_ERROR_INVALID_CONTEXT);
    EXPECT_TRUE(GetTrophyIds(1).empty()) << "no such set";
    Trophy2::Reset();
}

namespace {

// What a game's callback was told, and what it could ask of the trophy from there.
struct Told {
    s32 handle = 0;
    std::vector<std::pair<s32, s32>> trophies;
    std::vector<bool> unlocked;
};

void PS5_SYSV_ABI OnTrophy(s32 context, s32 trophy_id, void* userdata) {
    auto& told = *static_cast<Told*>(userdata);
    told.trophies.emplace_back(context, trophy_id);
    Libraries::Np::NpTrophy2::ProsperoNpTrophy2Data data{};
    Libraries::Np::NpTrophy2::sceNpTrophy2GetTrophyInfo(context, told.handle, trophy_id, nullptr,
                                                        &data);
    told.unlocked.push_back(data.unlocked);
}

} // namespace

TEST_F(TrophyTest, TheGameIsToldOfThem) {
    namespace Trophy2 = Libraries::Np::NpTrophy2;
    using Libraries::Np::NpManager::sceNpCheckCallback;
    using Pairs = std::vector<std::pair<s32, s32>>;
    auto conf = json::parse(CONF);
    conf["trophyNpCommId"] = "NPWR22222_00";
    Write(trophy2() / "npbind.dat", NpBind({"NPWR11111_00", "NPWR22222_00"}));
    Write(trophy2() / "trophy01.ucp", Container({{"tropconf.json", conf.dump()}}));
    Load();
    Trophy2::Reset();
    Told told;
    s32 context = 0;
    s32 other_context = 0;
    s32 other_label = 0;
    EXPECT_EQ(sceNpCheckCallback(), PROSPERO_OK) << "with nothing to tell, nor a callback";
    ASSERT_EQ(Trophy2::sceNpTrophy2CreateContext(&other_label, user, 1, 0), PROSPERO_OK);
    ASSERT_EQ(Trophy2::sceNpTrophy2CreateContext(&other_context, other_user, 0, 0), PROSPERO_OK);
    ASSERT_EQ(Trophy2::sceNpTrophy2CreateContext(&context, user, 0, 0), PROSPERO_OK);
    ASSERT_EQ(Trophy2::sceNpTrophy2CreateHandle(&told.handle), PROSPERO_OK);
    ASSERT_EQ(Trophy2::sceNpTrophy2RegisterContext(other_context, told.handle, 0), PROSPERO_OK);
    ASSERT_EQ(Trophy2::sceNpTrophy2RegisterContext(other_label, told.handle, 0), PROSPERO_OK);

    // Not before it has a callback, nor before its context is registered.
    ASSERT_EQ(Post("_UnlockTrophy", {{"_trophy_id", {Type::Int32, 1}}}, 0, other_user), Ids{1});
    ASSERT_EQ(Trophy2::sceNpTrophy2RegisterUnlockCallback(OnTrophy, &told), PROSPERO_OK);
    ASSERT_EQ(Post("_UnlockTrophy", {{"_trophy_id", {Type::Int32, 4}}}), Ids{4});
    EXPECT_EQ(sceNpCheckCallback(), PROSPERO_OK);
    EXPECT_EQ(told.trophies, Pairs{});

    // Only from the call, once, and with the platinum it brings.
    ASSERT_EQ(Trophy2::sceNpTrophy2RegisterContext(context, told.handle, 0), PROSPERO_OK);
    ASSERT_EQ(UnlockEvent(1), Ids{1});
    ASSERT_EQ(Progress(2, 10), (Ids{2, 0}));
    EXPECT_EQ(told.trophies, Pairs{});
    EXPECT_EQ(sceNpCheckCallback(), PROSPERO_OK);
    EXPECT_EQ(told.trophies, (Pairs{{context, 1}, {context, 2}, {context, 0}}));
    EXPECT_EQ(told.unlocked, (std::vector<bool>{true, true, true}));
    EXPECT_EQ(sceNpCheckCallback(), PROSPERO_OK);
    EXPECT_EQ(told.trophies.size(), 3u);

    // The other user's, by their context.
    ASSERT_EQ(Post("_UnlockTrophy", {{"_trophy_id", {Type::Int32, 4}}}, 0, other_user), Ids{4});
    EXPECT_EQ(sceNpCheckCallback(), PROSPERO_OK);
    ASSERT_EQ(told.trophies.size(), 4u);
    EXPECT_EQ(told.trophies.back(), std::pair(other_context, 4));

    // None is left for the next game.
    Trophy2::OnTrophyUnlocked(user, 0, 1);
    Trophy2::Reset();
    EXPECT_EQ(sceNpCheckCallback(), PROSPERO_OK);
    EXPECT_EQ(told.trophies.size(), 4u);
}
