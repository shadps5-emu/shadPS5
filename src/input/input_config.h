// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later
// History:
//   2026-12-21  the config half of shadPS4's input_handler.cpp in JSON:
//               default.json, global.json, hotkeys.json and custom_input_configs/<game id>.json in
//               the user directory. Only the hotkeys shadPS5 has: full screen, the FPS counter,
//               adding and removing a user, and quit.

// Input configuration: which host key or pad control drives which PS5 pad
// output, and which key fires which emulator hotkey.
//
// Based on the config half of shadPS4's src/input/input_handler.cpp -- the same
// files in the same directory, the same per-game-with-default resolution, the
// same binding grammar -- with the storage changed from INI to JSON.
//
// ── why JSON ─────────────────────────────────────────────────────────
//
// nlohmann is already a dependency of both this emulator and shadLauncher5
// (users.json, param.json, the settings), so a launcher remapping UI can read
// and write the same files. The cost is that JSON has no comments; see the note
// on Load() for what is done about that.
//
// ── the files ────────────────────────────────────────────────────────
//
//   <user dir>/default.json                         bindings, used when a game has none
//   <user dir>/global.json                          bindings added to every game's
//   <user dir>/hotkeys.json                         emulator hotkeys
//   <user dir>/custom_input_configs/<game id>.json  that game's bindings
//
// Two departures from upstream, both deliberate.
//
// The layout: shadPS4 keeps all four in input_config/. Here the per-game files
// have a directory of their own, custom_input_configs/ -- the name the
// launcher knows it by (PathType::CustomInputConfigs), so the two agree
// without either having to translate -- and the three that are not about one
// particular game sit at the top of the user directory beside users.json. So
// "what is in custom_input_configs/" answers "which games have their own
// controls", rather than that plus three files that are not games.
//
// The split: upstream keeps hotkeys inside global.ini alongside the all-games
// bindings. They are separated here because they have different owners. A
// bindings file is written once when missing and never rewritten, so what a
// person edits into it -- comments included -- survives. hotkeys.json is
// machine-maintained: it gains any hotkey a later build adds, which means
// rewriting it.
#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace Input::Bindings {

// The three keys upstream's InputBinding(key1, key2, key3) holds. A chord: all
// of them must be held for the binding to fire.
inline constexpr std::size_t BINDING_KEYS_MAX = 3;

// One "output = input" line. Names are not validated here -- this layer knows
// the shape of the file, not the vocabulary of the binding engine, which is
// what turns "kp8" and "triangle" into ids.
struct Binding {
    std::string output;                // "triangle", "axis_left_x", "hotkey_quit"
    std::vector<std::string> inputs;   // 1..BINDING_KEYS_MAX, all held together
    std::optional<int> input_gamepad;  // upstream's "cross:1"
    std::optional<int> output_gamepad; // upstream's "cross:1 =" on the left
    int line = 0;                      // index in the file's array, for messages
};

// The ports a file can name, counted from 1 as a person writes them. The engine
// counts players from 0 and has its own PORT_COUNT derived from these; see the
// note on gamepad ids at the top of input_engine.h.
//
// Load() brings both sides of a binding into this range, because out of range
// used to mean two different things: an output was clamped when the binding was
// built, while an input was kept as written -- and since no event ever carries a
// port outside the range, such a binding simply never fired, with nothing said
// about why.
inline constexpr int PORT_MIN = 1;
inline constexpr int PORT_MAX = 4;

// Which stick the mouse drives when mouse-to-joystick is switched on.
// Upstream's mouse_to_joystick line, whose values are these same words.
enum class MouseJoystick { None, Left, Right };

// Upstream's mouse_movement_params.
struct MouseParams {
    float deadzone_offset = 0.5f;
    float speed = 1.0f;
    float speed_offset = 0.125f;

    // The right stick: it is what a camera is on nearly every title.
    MouseJoystick to_joystick = MouseJoystick::Right;
};

// One analog input's dead zone, as upstream's *_deadzone arrays hold it.
struct Deadzone {
    int min = 1;
    int max = 127;
};

struct Deadzones {
    Deadzone left_stick;
    Deadzone right_stick;
    Deadzone left_trigger;
    Deadzone right_trigger;
};

struct Config {
    std::vector<Binding> bindings;
    MouseParams mouse;
    Deadzones deadzones;

    // Every hotkey the build knows about, in the order HotkeyDefaults() lists
    // them. Separate from `bindings` because they come from their own file.
    std::vector<Binding> hotkeys;
};

// Where the per-game files live. Created if missing, even when empty, so it is
// an obvious place to put one.
std::filesystem::path ConfigDir();

// The three files that are not about one particular game.
std::filesystem::path DefaultBindingsFile();
std::filesystem::path GlobalBindingsFile();

// The bindings file for a game, and the hotkeys file.
//
// `game_id` empty, or equal to "default", resolves to default.json. A game with
// no file of its own also resolves to default.json rather than to an empty
// config -- the fallback upstream's comment describes.
std::filesystem::path BindingsFile(const std::string& game_id);
std::filesystem::path HotkeysFile();

// Writes default.json and global.json if they are missing, and merges into
// hotkeys.json any hotkey it does not yet mention. Safe to call repeatedly.
// Called by Load().
//
// global.json is created empty rather than left absent: upstream creates its
// global.ini for the same reason, which is that a file nobody creates is a
// feature nobody finds.
void EnsureFiles();

// Reads the bindings for a game, the all-games bindings, and the hotkeys.
//
// Parsed with comments allowed, so `//` in a hand-edited file is not an error.
// Nothing here rewrites a bindings file, which is what lets those comments and
// whatever else someone put there survive: the only file this writes is
// hotkeys.json, and only to add hotkeys that were missing.
//
// A file that cannot be read, or is not the shape this expects, yields an empty
// result for that file and a message in the log -- never an exception, and
// never a silent success that would look like "you have no bindings".
Config Load(const std::string& game_id);

// The two files as they are written when missing. Comments included: this is
// the documentation someone editing them reads.
std::string DefaultBindingsJson();
std::string DefaultGlobalJson();

// The hotkeys this build knows about and the keys they take when unset, in the
// order they are written. Upstream's names, where upstream has one.
const std::vector<Binding>& HotkeyDefaults();

// ── validation ───────────────────────────────────────────────────────
//
// Names are strings up to this point: the config layer knows the shape of a
// file, and src/core/input/input_ids.h knows the vocabulary. This is where the
// two meet.

struct Problem {
    std::string file;   // which file it came from
    int index = 0;      // which entry of its bindings array
    std::string output; // the binding's output, for saying which one
    std::string name;   // the name that was not recognised
    std::string reason;
};

// Every name in `config` that no table knows, with enough to say where it came
// from. An empty result means every binding can be built.
//
// Reported rather than thrown, and rather than dropped: a typo in one line
// should cost that line, not the file, and someone whose binding silently does
// nothing has no way to find out why.
std::vector<Problem> Validate(const Config& config);

// Writes each problem to the log. Separated from Validate so a caller that
// wants to show them somewhere else -- a remapping UI, eventually -- can.
void ReportProblems(const std::vector<Problem>& problems);

} // namespace Input::Bindings
