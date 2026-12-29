// SPDX-FileCopyrightText: Copyright 2026 shadPS5 Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <istream>
#include <mutex>
#include <sstream>
#include <streambuf>
#include <string>
#include <vector>

#include "core/ipc/ipc.h"

using namespace std::chrono_literals;

namespace {

// The launcher's end of stdin: reading waits for Send or Close.
class PipeBuffer : public std::streambuf {
public:
    void Send(const std::string& text) {
        std::scoped_lock lock{mutex};
        pending += text;
        changed.notify_all();
    }
    void Close() {
        std::scoped_lock lock{mutex};
        closed = true;
        changed.notify_all();
    }

protected:
    int_type underflow() override {
        std::unique_lock lock{mutex};
        changed.wait(lock, [&] { return !pending.empty() || closed; });
        if (pending.empty()) {
            return traits_type::eof();
        }
        current = std::move(pending);
        pending.clear();
        setg(current.data(), current.data(), current.data() + current.size());
        return traits_type::to_int_type(current[0]);
    }

private:
    std::mutex mutex;
    std::condition_variable changed;
    std::string pending;
    std::string current;
    bool closed = false;
};

class IpcTest : public ::testing::Test {
protected:
    Core::IPC::Commands Commands() {
        return {
            .pause = [this] { Record("pause"); },
            .resume = [this] { Record("resume"); },
            .stop = [this] { Record("stop"); },
            .toggle_fullscreen = [this] { Record("fullscreen"); },
            .adjust_volume =
                [this](int volume, bool game_specific) {
                    Record("volume " + std::to_string(volume) + (game_specific ? " game" : ""));
                },
            .reload_inputs = [this](const std::string& id) { Record("inputs " + id); },
            .patch_memory =
                [this](Core::MemoryPatch patch) {
                    std::string what = "patch " + patch.name + '|' + patch.address + '|' +
                                       patch.value + '|' + patch.target + '|' + patch.size;
                    what += patch.is_offset ? " offset" : "";
                    what += patch.little_endian ? " little" : "";
                    Record(what + ' ' + std::to_string(static_cast<int>(patch.mask)) + ' ' +
                           std::to_string(patch.mask_offset));
                },
            .closed = [this] { Record("closed"); },
        };
    }

    void Record(const std::string& what) {
        std::scoped_lock lock{mutex};
        calls.push_back(what);
        changed.notify_all();
    }

    // Ends the input and gives what the commands did, once all have been read.
    std::vector<std::string> Finish() {
        pipe.Close();
        std::unique_lock lock{mutex};
        EXPECT_TRUE(changed.wait_for(lock, 10s,
                                     [&] { return !calls.empty() && calls.back() == "closed"; }));
        return calls;
    }

    void TearDown() override {
        // The reading thread uses the streams until then.
        Finish();
    }

    PipeBuffer pipe;
    std::istream in{&pipe};
    std::ostringstream out;
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<std::string> calls;
    Core::IPC ipc{in, out, Commands()};
};

using Calls = std::vector<std::string>;

} // namespace

TEST(IpcErrorTest, IsOneLine) {
    std::ostringstream out;
    Core::IPC::SendError(out, "Assertion Failed!\nNo \"x\"\r\n");
    EXPECT_EQ(out.str(), ";ERROR Assertion Failed! No \"x\"  \n");
}

TEST_F(IpcTest, Handshake) {
    pipe.Send("RUN\n");
    EXPECT_TRUE(ipc.Connect(10s));
    // What both of the launchers look for.
    EXPECT_EQ(out.str(), ";#IPC_ENABLED\n;ENABLE_MEMORY_PATCH\n;ENABLE_EMU_CONTROL\n;#IPC_END\n");
    pipe.Send("START\n");
    EXPECT_TRUE(ipc.WaitForStart());
}

TEST_F(IpcTest, NoAnswer) {
    EXPECT_FALSE(ipc.Connect(10ms));
}

TEST_F(IpcTest, StoppedBeforeTheStart) {
    pipe.Send("RUN\nSTOP\nSTART\n");
    EXPECT_EQ(Finish(), (Calls{"stop", "closed"}));
    EXPECT_FALSE(ipc.WaitForStart());
}

TEST_F(IpcTest, LauncherGoneBeforeTheStart) {
    pipe.Close();
    EXPECT_FALSE(ipc.Connect(10s));
    EXPECT_FALSE(ipc.WaitForStart());
}

TEST_F(IpcTest, Commands) {
    pipe.Send("RUN\nSTART\nPAUSE\nRESUME\nTOGGLE_FULLSCREEN\n");
    pipe.Send("ADJUST_VOLUME\n40\n0\nADJUST_VOLUME\n70\n1\n");
    pipe.Send("RELOAD_INPUTS\nPPSA01234\nRELOAD_INPUTS\n\nSTOP\n");
    EXPECT_EQ(Finish(), (Calls{"pause", "resume", "fullscreen", "volume 40", "volume 70 game",
                               "inputs PPSA01234", "inputs ", "stop", "closed"}));
    EXPECT_EQ(out.str(), "");
}

TEST_F(IpcTest, MemoryPatches) {
    pipe.Send("PATCH_MEMORY\nSTOP\n0x10\n9090\n\n\n1\n0\n0\n0\n");
    pipe.Send("PATCH_MEMORY\n60 FPS\n48 ?? 8B\n01\nCC CC\n6\n0\n1\n2\n-4\n");
    // The game is resumed for one that comes while it's paused, and then paused again.
    pipe.Send("PAUSE\nPATCH_MEMORY\ncheat\n20\n90\n\n\n1\n0\n0\n0\nRESUME\n");
    // Cut off.
    pipe.Send("PATCH_MEMORY\nlast\n20\n");
    EXPECT_EQ(Finish(), (Calls{"patch STOP|0x10|9090|| offset 0 0",
                               "patch 60 FPS|48 ?? 8B|01|CC CC|6 little 2 -4", "pause", "resume",
                               "patch cheat|20|90|| offset 0 0", "pause", "resume", "closed"}));
}

// Neither a patch's arguments nor anything wrong is taken for a command, or stops the emulator.
TEST_F(IpcTest, WhatItCantDo) {
    pipe.Send("PATCH_MEMORY\nSTOP\n0x10\n90\n\n\n1\n0\n3\n0\n");
    pipe.Send("PATCH_MEMORY\nSTOP\n0x10\n90\n\n\n1\nx\n0\n0\nPAUSE\n");
    pipe.Send("ADJUST_VOLUME\nloud\n0\nADJUST_VOLUME\n-5\n0\nADJUST_VOLUME\n99999999999\n0\n");
    pipe.Send("DANCE\n\nRESUME\r\nADJUST_VOLUME\n");
    EXPECT_EQ(Finish(), (Calls{"pause", "resume", "closed"}));
    EXPECT_EQ(out.str(), ";UNKNOWN CMD: DANCE\n");
}
