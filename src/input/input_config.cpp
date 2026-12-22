// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-21  the config half of shadPS4's input_handler.cpp in JSON:
//               default.json, global.json, hotkeys.json and custom_input_configs/<game id>.json in
//               the user directory. Only the hotkeys shadPS5 has: full screen, the FPS counter,
//               adding and removing a user, and quit.
//   2026-12-21  hotkey_port_config, F3, for the port overlay.

#include "input/input_config.h"

#include <algorithm>
#include <fstream>
#include <optional>

#include <nlohmann/json.hpp>

#include "common/logging/log.h"
#include "common/path_util.h"
#include "input/input_ids.h"

namespace fs = std::filesystem;
using json = nlohmann::json;

namespace Input::Bindings {

namespace {

constexpr const char* CONFIG_DIR_NAME = "custom_input_configs";
constexpr const char* DEFAULT_STEM = "default";
constexpr const char* GLOBAL_STEM = "global";
constexpr int FORMAT_VERSION = 1;

// Read with comments and trailing commas tolerated. These files are meant to be
// edited by hand, and a stray trailing comma refusing to load someone's whole
// control scheme is a poor trade for strictness.
std::optional<json> ParseFile(const fs::path& path) {
    std::ifstream in(path);
    if (!in.is_open()) {
        return std::nullopt;
    }
    const std::string text{std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};

    auto parsed = json::parse(text, /*cb=*/nullptr, /*allow_exceptions=*/false,
                              /*ignore_comments=*/true, /*ignore_trailing_commas=*/true);
    if (parsed.is_discarded()) {
        LOG_ERROR(Input, "{} is not valid JSON; ignoring it", path.string());
        return std::nullopt;
    }
    if (!parsed.is_object()) {
        LOG_ERROR(Input, "{} is not an object; ignoring it", path.string());
        return std::nullopt;
    }
    return parsed;
}

std::string GetString(const json& obj, const char* key) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_string()) {
        return {};
    }
    return it->get<std::string>();
}

// Leading and trailing whitespace only. Upstream strips *all* whitespace from
// its lines, which it can do because an INI line has no place for a space --
// here a name is a JSON string and stripping its interior would change it.
std::string Trim(std::string s) {
    const auto not_space = [](unsigned char c) { return std::isspace(c) == 0; };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), not_space));
    s.erase(std::find_if(s.rbegin(), s.rend(), not_space).base(), s.end());
    return s;
}

// "cross:1" -> {"cross", 1}. Upstream's suffix, kept so the vocabulary of a
// binding is the same in both projects.
std::pair<std::string, std::optional<int>> SplitGamepadId(const std::string& text) {
    const auto colon = text.find(':');
    if (colon == std::string::npos) {
        return {Trim(text), std::nullopt};
    }
    const auto name = Trim(text.substr(0, colon));
    const auto id_text = Trim(text.substr(colon + 1));
    try {
        return {name, std::stoi(id_text)};
    } catch (const std::exception&) {
        LOG_WARNING(Input, "'{}' has a gamepad id that is not a number; ignoring the id", text);
        return {name, std::nullopt};
    }
}

// A port a file named, brought into range.
//
// Both sides go through this. They did not used to: an output was clamped later,
// when the binding was turned into a connection, and an input was left exactly
// as written -- which meant a typo like "cross:5" on the input side produced a
// binding no event could ever match, and said nothing at all about it. Clamping
// is upstream's behaviour (std::clamp(output_gamepad - 1, 0, 3)); the warning is
// new, because silently playing a binding on a different player than the
// file asked for is worth a line in the log.
std::optional<int> ClampPort(std::optional<int> port, const char* side, const std::string& output,
                             const fs::path& path, int index) {
    if (!port.has_value()) {
        return std::nullopt;
    }
    const auto in_range = std::clamp(*port, PORT_MIN, PORT_MAX);
    if (in_range != *port) {
        LOG_WARNING(Input, "{}: binding {} ('{}') names {} port {}; there are only {}, using {}",
                    path.string(), index, output, side, *port, PORT_MAX, in_range);
    }
    return in_range;
}

// One entry of a "bindings" array.
std::optional<Binding> ReadBinding(const json& entry, int index, const fs::path& path) {
    if (!entry.is_object()) {
        LOG_WARNING(Input, "{}: binding {} is not an object; skipping it", path.string(), index);
        return std::nullopt;
    }

    Binding binding;
    binding.line = index;

    const auto output = GetString(entry, "output");
    if (output.empty()) {
        LOG_WARNING(Input, "{}: binding {} has no output; skipping it", path.string(), index);
        return std::nullopt;
    }
    std::tie(binding.output, binding.output_gamepad) = SplitGamepadId(output);

    // A string for the common single-key case, an array for a chord. Upstream
    // writes "lctrl, lshift, end" and splits on the comma; here the array is
    // the chord, so nothing has to be split and a key whose name contained a
    // comma would not be misread.
    const auto input = entry.find("input");
    if (input == entry.end()) {
        LOG_WARNING(Input, "{}: binding {} ('{}') has no input; skipping it", path.string(), index,
                    binding.output);
        return std::nullopt;
    }

    std::vector<std::string> raw;
    if (input->is_string()) {
        raw.push_back(input->get<std::string>());
    } else if (input->is_array()) {
        for (const auto& key : *input) {
            if (key.is_string()) {
                raw.push_back(key.get<std::string>());
            }
        }
    } else {
        LOG_WARNING(Input,
                    "{}: binding {} ('{}') has an input that is neither a string nor an "
                    "array; skipping it",
                    path.string(), index, binding.output);
        return std::nullopt;
    }

    if (raw.empty()) {
        LOG_WARNING(Input, "{}: binding {} ('{}') has an empty input; skipping it", path.string(),
                    index, binding.output);
        return std::nullopt;
    }
    if (raw.size() > BINDING_KEYS_MAX) {
        // Upstream's InputBinding holds three. Truncating rather than dropping
        // the line: the first three are what the person meant to press.
        LOG_WARNING(Input, "{}: binding {} ('{}') names {} keys; only the first {} are used",
                    path.string(), index, binding.output, raw.size(), BINDING_KEYS_MAX);
        raw.resize(BINDING_KEYS_MAX);
    }

    for (const auto& key : raw) {
        auto [name, gamepad] = SplitGamepadId(key);
        if (name.empty()) {
            continue;
        }
        // The gamepad id belongs to the binding, not to each key; the last one
        // named wins, which is how upstream reads it too.
        if (gamepad.has_value()) {
            binding.input_gamepad = gamepad;
        }
        binding.inputs.push_back(std::move(name));
    }

    if (binding.inputs.empty()) {
        LOG_WARNING(Input, "{}: binding {} ('{}') names no usable key; skipping it", path.string(),
                    index, binding.output);
        return std::nullopt;
    }

    // An explicit "gamepad" field wins over a ":n" suffix, being the more
    // deliberate of the two.
    if (const auto it = entry.find("gamepad"); it != entry.end() && it->is_number_integer()) {
        binding.input_gamepad = it->get<int>();
    }

    // Last, so that whichever of the three ways of naming a port won is the one
    // that gets checked.
    binding.input_gamepad = ClampPort(binding.input_gamepad, "input", binding.output, path, index);
    binding.output_gamepad =
        ClampPort(binding.output_gamepad, "output", binding.output, path, index);

    return binding;
}

void ReadBindingsInto(const json& doc, const fs::path& path, std::vector<Binding>& out) {
    const auto bindings = doc.find("bindings");
    if (bindings == doc.end()) {
        return; // a file with only settings in it is fine
    }
    if (!bindings->is_array()) {
        LOG_WARNING(Input, "{}: \"bindings\" is not an array; ignoring it", path.string());
        return;
    }

    int index = 0;
    for (const auto& entry : *bindings) {
        if (auto binding = ReadBinding(entry, index, path)) {
            out.push_back(std::move(*binding));
        }
        index++;
    }
}

float ReadFloat(const json& obj, const char* key, float fallback) {
    const auto it = obj.find(key);
    if (it == obj.end() || !it->is_number()) {
        return fallback;
    }
    return it->get<float>();
}

Deadzone ReadDeadzone(const json& parent, const char* key, Deadzone fallback) {
    const auto it = parent.find(key);
    if (it == parent.end() || !it->is_object()) {
        return fallback;
    }
    Deadzone zone = fallback;
    if (const auto min = it->find("min"); min != it->end() && min->is_number_integer()) {
        zone.min = min->get<int>();
    }
    if (const auto max = it->find("max"); max != it->end() && max->is_number_integer()) {
        zone.max = max->get<int>();
    }
    if (zone.min > zone.max) {
        LOG_WARNING(Input, "dead zone '{}' has min {} above max {}; using the defaults", key,
                    zone.min, zone.max);
        return fallback;
    }
    return zone;
}

void ReadSettingsInto(const json& doc, Config& config) {
    if (const auto mouse = doc.find("mouse"); mouse != doc.end() && mouse->is_object()) {
        config.mouse.deadzone_offset =
            ReadFloat(*mouse, "deadzone_offset", config.mouse.deadzone_offset);
        config.mouse.speed = ReadFloat(*mouse, "speed", config.mouse.speed);
        config.mouse.speed_offset = ReadFloat(*mouse, "speed_offset", config.mouse.speed_offset);

        const auto stick = GetString(*mouse, "to_joystick");
        if (stick == "right") {
            config.mouse.to_joystick = MouseJoystick::Right;
        } else if (stick == "left") {
            config.mouse.to_joystick = MouseJoystick::Left;
        } else if (stick == "none") {
            config.mouse.to_joystick = MouseJoystick::None;
        } else if (!stick.empty()) {
            LOG_WARNING(Input, "'{}' is not a stick the mouse can drive; keeping the right one",
                        stick);
        }
    }

    if (const auto zones = doc.find("deadzones"); zones != doc.end() && zones->is_object()) {
        config.deadzones.left_stick =
            ReadDeadzone(*zones, "left_stick", config.deadzones.left_stick);
        config.deadzones.right_stick =
            ReadDeadzone(*zones, "right_stick", config.deadzones.right_stick);
        config.deadzones.left_trigger =
            ReadDeadzone(*zones, "left_trigger", config.deadzones.left_trigger);
        config.deadzones.right_trigger =
            ReadDeadzone(*zones, "right_trigger", config.deadzones.right_trigger);
    }
}

bool WriteText(const fs::path& path, const std::string& text) {
    std::ofstream out(path, std::ios::trunc);
    if (!out.is_open()) {
        LOG_ERROR(Input, "Could not write {}", path.string());
        return false;
    }
    out << text;
    if (!out.good()) {
        LOG_ERROR(Input, "Failed while writing {}", path.string());
        return false;
    }
    return true;
}

// One binding as a line of JSON, used when hotkeys.json is written.
std::string BindingLine(const Binding& binding) {
    std::string text = "        { \"output\": " + json(binding.output).dump() + ", \"input\": ";
    if (binding.inputs.size() == 1) {
        text += json(binding.inputs.front()).dump();
    } else {
        text += json(binding.inputs).dump();
    }
    text += " }";
    return text;
}

} // namespace

// The user directory itself, which is where the three files that are not about
// one particular game live: default.json, global.json and hotkeys.json, beside
// users.json.
static fs::path UserRoot() {
    return Common::FS::GetUserPath(Common::FS::PathType::UserDir);
}

fs::path ConfigDir() {
    const auto dir = UserRoot() / CONFIG_DIR_NAME;
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        LOG_ERROR(Input, "Could not create {}: {}", dir.string(), ec.message());
    }
    return dir;
}

fs::path DefaultBindingsFile() {
    return UserRoot() / (std::string{DEFAULT_STEM} + ".json");
}

fs::path GlobalBindingsFile() {
    return UserRoot() / (std::string{GLOBAL_STEM} + ".json");
}

fs::path BindingsFile(const std::string& game_id) {
    if (game_id.empty() || game_id == DEFAULT_STEM) {
        return DefaultBindingsFile();
    }

    const auto per_game = ConfigDir() / (game_id + ".json");
    std::error_code ec;
    if (fs::exists(per_game, ec) && !ec) {
        return per_game;
    }
    // The fallback upstream describes: a game with no file of its own uses the
    // default one rather than having no bindings at all.
    return DefaultBindingsFile();
}

fs::path HotkeysFile() {
    return UserRoot() / "hotkeys.json";
}

const std::vector<Binding>& HotkeyDefaults() {
    // Upstream's names and keys, from the default_bindings_to_add map in
    // input_handler.cpp, minus the ones this emulator has nothing to fire yet: a
    // hotkey the build writes and lets you rebind, but that does nothing when
    // pressed, is worse than none. A name a later build adds is appended to
    // hotkeys.json then; one this build doesn't know is reported and skipped.
    static const std::vector<Binding> defaults = {
        {"hotkey_fullscreen", {"f11"}, std::nullopt, std::nullopt, 0},
        {"hotkey_show_fps", {"f10"}, std::nullopt, std::nullopt, 0},
        {"hotkey_add_virtual_user", {"f5"}, std::nullopt, std::nullopt, 0},
        {"hotkey_remove_virtual_user", {"f4"}, std::nullopt, std::nullopt, 0},
        // Not in upstream.
        {"hotkey_port_config", {"f3"}, std::nullopt, std::nullopt, 0},
        {"hotkey_quit", {"lctrl", "lshift", "end"}, std::nullopt, std::nullopt, 0},
    };
    return defaults;
}

std::string DefaultBindingsJson() {
    // Written once, when the file is missing, and never rewritten -- so these
    // comments survive whatever else happens. That is the whole reason nothing
    // in this file serialises a bindings file back out.
    return R"({
    // Input bindings. Lost? Every name on the left is a PS5 pad control; every
    // name on the right is a key on your keyboard or a control on your pad.
    //
    // The same output can appear as often as you like -- each line is another
    // way to press it. "input" takes one name, or a list of up to three names
    // that must be held together.
    //
    // Comments and trailing commas are allowed. This file is never rewritten by
    // the emulator, so anything you put here stays put.
    "version": 1,

    "bindings": [
        // ── keyboard ────────────────────────────────────────────────
        { "output": "triangle", "input": "kp8" },
        { "output": "circle",   "input": "kp6" },
        { "output": "cross",    "input": "kp2" },
        { "output": "square",   "input": "kp4" },

        // Alternatives for keyboards without a keypad.
        { "output": "triangle", "input": "c" },
        { "output": "circle",   "input": "b" },
        { "output": "cross",    "input": "n" },
        { "output": "square",   "input": "v" },

        { "output": "l1", "input": "q" },
        { "output": "r1", "input": "u" },
        { "output": "l2", "input": "e" },
        { "output": "r2", "input": "o" },
        { "output": "l3", "input": "x" },
        { "output": "r3", "input": "m" },

        { "output": "options",         "input": "enter" },
        { "output": "touchpad_center", "input": "space" },

        { "output": "pad_up",    "input": "up" },
        { "output": "pad_down",  "input": "down" },
        { "output": "pad_left",  "input": "left" },
        { "output": "pad_right", "input": "right" },

        { "output": "axis_left_x_minus", "input": "a" },
        { "output": "axis_left_x_plus",  "input": "d" },
        { "output": "axis_left_y_minus", "input": "w" },
        { "output": "axis_left_y_plus",  "input": "s" },

        { "output": "axis_right_x_minus", "input": "j" },
        { "output": "axis_right_x_plus",  "input": "l" },
        { "output": "axis_right_y_minus", "input": "i" },
        { "output": "axis_right_y_plus",  "input": "k" },

        // ── controller ──────────────────────────────────────────────
        { "output": "triangle", "input": "triangle" },
        { "output": "circle",   "input": "circle" },
        { "output": "cross",    "input": "cross" },
        { "output": "square",   "input": "square" },

        { "output": "l1", "input": "l1" },
        { "output": "l2", "input": "l2" },
        { "output": "l3", "input": "l3" },
        { "output": "r1", "input": "r1" },
        { "output": "r2", "input": "r2" },
        { "output": "r3", "input": "r3" },

        { "output": "options",         "input": "options" },
        { "output": "touchpad_center", "input": "back" },

        // A pad that has a real touchpad, such as a DualSense. The touchpad can
        // only be bound to itself.
        { "output": "touchpad_center", "input": "touchpad_center" },

        { "output": "pad_up",    "input": "pad_up" },
        { "output": "pad_down",  "input": "pad_down" },
        { "output": "pad_left",  "input": "pad_left" },
        { "output": "pad_right", "input": "pad_right" },

        { "output": "axis_left_x",  "input": "axis_left_x" },
        { "output": "axis_left_y",  "input": "axis_left_y" },
        { "output": "axis_right_x", "input": "axis_right_x" },
        { "output": "axis_right_y", "input": "axis_right_y" }
    ],
}
)";
}

std::string DefaultGlobalJson() {
    // Upstream writes the same thing into global.ini when it is missing, and
    // for the same reason: a file nobody creates is a feature nobody finds.
    // Empty of bindings on purpose -- it adds to whatever the game already has
    // rather than replacing it.
    return R"({
    // Anything here is loaded for every game, on top of that game's own
    // bindings or default.json. A good place for something you always want,
    // whatever you are playing.
    //
    // These add to the other file rather than replacing it: two bindings for
    // one output are two ways to press it, not a conflict.
    //
    // A "mouse" or "deadzones" block works here too, and applies to every game.
    // Those are settings rather than bindings, so they do not add up: a game
    // that sets the same one in its own file wins.
    "version": 1,

    "bindings": [
    ]
}
)";
}

void EnsureFiles() {
    ConfigDir(); // created even when empty, so it is an obvious place to put a per-game file

    const auto default_file = DefaultBindingsFile();
    std::error_code ec;
    if (!fs::exists(default_file, ec) || ec) {
        if (WriteText(default_file, DefaultBindingsJson())) {
            LOG_INFO(Input, "Wrote the default input bindings to {}", default_file.string());
        }
    }

    const auto global_file = GlobalBindingsFile();
    if (!fs::exists(global_file, ec) || ec) {
        if (WriteText(global_file, DefaultGlobalJson())) {
            LOG_INFO(Input, "Wrote an empty all-games bindings file to {}", global_file.string());
        }
    }

    // hotkeys.json is the one file here that gets rewritten, and only ever to
    // add a hotkey it does not mention. Upstream does the same thing to
    // global.ini by appending; the effect is that a build which introduces a
    // hotkey does not leave it unbound, and that a hotkey someone deliberately
    // rebound is left alone.
    const auto hotkeys_file = HotkeysFile();
    std::vector<Binding> existing;
    if (const auto doc = ParseFile(hotkeys_file)) {
        ReadBindingsInto(*doc, hotkeys_file, existing);
    }

    std::vector<Binding> merged = existing;
    std::vector<std::string> added;
    for (const auto& fallback : HotkeyDefaults()) {
        const auto known = std::any_of(existing.begin(), existing.end(), [&](const Binding& b) {
            return b.output == fallback.output;
        });
        if (!known) {
            merged.push_back(fallback);
            added.push_back(fallback.output);
        }
    }

    if (!added.empty() || !fs::exists(hotkeys_file, ec)) {
        std::string text =
            "{\n"
            "    // Emulator hotkeys. Unlike the bindings files, this one is rewritten when a\n"
            "    // new build adds a hotkey -- anything already here is kept exactly as it is,\n"
            "    // and only missing hotkeys are appended. Comments you add below the bindings\n"
            "    // array will not survive that, so put them here at the top.\n"
            "    //\n"
            "    // \"input\" takes one key, or a list of keys that must be held together.\n"
            "    \"version\": " +
            std::to_string(FORMAT_VERSION) +
            ",\n"
            "\n"
            "    \"bindings\": [\n";
        for (std::size_t i = 0; i < merged.size(); i++) {
            text += BindingLine(merged[i]);
            text += (i + 1 < merged.size()) ? ",\n" : "\n";
        }
        text += "    ]\n}\n";

        if (WriteText(hotkeys_file, text)) {
            if (added.empty()) {
                LOG_INFO(Input, "Wrote the default hotkeys to {}", hotkeys_file.string());
            } else {
                LOG_INFO(Input, "Added {} hotkey(s) to {} that it did not mention", added.size(),
                         hotkeys_file.string());
            }
        }
    }
}

Config Load(const std::string& game_id) {
    EnsureFiles();

    Config config;

    // The all-games file is read first and kept, because its two halves are
    // wanted at different moments. Its *settings* have to be in place before
    // the game's own file is read, so that the game's file can override them;
    // its *bindings* are appended afterwards. Upstream gets both from one pass
    // for the same reason -- it runs global.ini through the line processor
    // before the per-game file, and a later line wins.
    //
    // Settings used to be read only from the game's file, which made a dead
    // zone or a mouse speed in global.json parse cleanly and then do nothing:
    // no error, no warning, just a setting that would not take.
    const auto global_file = GlobalBindingsFile();
    std::optional<json> global_doc;
    std::error_code ec;
    if (fs::exists(global_file, ec) && !ec) {
        global_doc = ParseFile(global_file);
        if (global_doc) {
            ReadSettingsInto(*global_doc, config);
        }
    }

    // The game's bindings, or the default ones. Its settings land on top of
    // whatever the all-games file asked for -- the more specific file wins, and
    // a setting it says nothing about keeps the value already there rather than
    // falling back to the built-in default.
    const auto bindings_file = BindingsFile(game_id);
    if (const auto doc = ParseFile(bindings_file)) {
        ReadBindingsInto(*doc, bindings_file, config.bindings);
        ReadSettingsInto(*doc, config);
        LOG_INFO(Input, "Loaded {} binding(s) from {}", config.bindings.size(),
                 bindings_file.string());
    } else {
        LOG_WARNING(Input, "No usable bindings in {}", bindings_file.string());
    }

    // Then the all-games bindings, appended. Nothing overrides, because two
    // bindings for one output are two ways to press it rather than a conflict.
    if (global_doc) {
        const auto before = config.bindings.size();
        ReadBindingsInto(*global_doc, global_file, config.bindings);
        LOG_INFO(Input, "Loaded {} binding(s) from {}", config.bindings.size() - before,
                 global_file.string());
    }

    const auto hotkeys_file = HotkeysFile();
    if (const auto doc = ParseFile(hotkeys_file)) {
        ReadBindingsInto(*doc, hotkeys_file, config.hotkeys);
    }
    if (config.hotkeys.empty()) {
        LOG_WARNING(Input, "No usable hotkeys in {}; using the built-in ones",
                    hotkeys_file.string());
        config.hotkeys = HotkeyDefaults();
    }

    return config;
}

std::vector<Problem> Validate(const Config& config) {
    std::vector<Problem> problems;

    const auto check = [&](const Binding& binding, const std::string& file, bool is_hotkey) {
        // A hotkey's output is its own name, which this layer holds the list of;
        // everything else has to be a pad control the tables know.
        if (is_hotkey) {
            const auto& known = HotkeyDefaults();
            const auto found = std::any_of(known.begin(), known.end(), [&](const Binding& b) {
                return b.output == binding.output;
            });
            if (!found) {
                problems.push_back({file, binding.line, binding.output, binding.output,
                                    "not a hotkey this build has"});
            }
        } else if (!IsKnownOutput(binding.output)) {
            problems.push_back({file, binding.line, binding.output, binding.output,
                                "not a pad control this build has"});
        }

        for (const auto& name : binding.inputs) {
            if (!IsKnownInput(name)) {
                problems.push_back(
                    {file, binding.line, binding.output, name, "not a key or control"});
            }
        }
    };

    for (const auto& binding : config.bindings) {
        check(binding, "bindings", false);
    }
    for (const auto& hotkey : config.hotkeys) {
        check(hotkey, "hotkeys", true);
    }

    return problems;
}

void ReportProblems(const std::vector<Problem>& problems) {
    for (const auto& problem : problems) {
        LOG_WARNING(Input, "{}: entry {} ('{}') names '{}', which is {}", problem.file,
                    problem.index, problem.output, problem.name, problem.reason);
    }
}

} // namespace Input::Bindings
