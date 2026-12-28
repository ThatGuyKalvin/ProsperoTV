// ProsperoTV - A stand-in PlayStation 5 for the player tests: decoder, sound, display, clock.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
//
// The player and its decoder backend (src/iptv_native_backend.c) are the real ones. What is
// replaced is one level lower: the system calls they make. The stand-ins write down what they
// were given, and the tests read it here.
#pragma once

#include "iptv_input.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace console
{

// The console's clock runs this many times faster than the PC's (PLAYER_TEST_SPEED). Everything
// that waits or measures inside the player follows it, so its timeouts and pacing keep their
// proportions while a test takes a fraction of the time.
double Speed();
// CLOCK_MONOTONIC as the player sees it.
std::uint64_t Now();
void SleepUntil(std::uint64_t console_us);

// One access unit the video decoder was given.
struct Unit
{
    unsigned decoder = 0; // which decoder since Reset(), from 1
    unsigned run = 0;     // counts the decoder's resets: one per seek or timeline change
    std::uint64_t pts_us = 0, hash = 0;
    bool keyframe = false;
    unsigned width = 0, height = 0;
};
// One picture that reached the screen. Redrawing a paused picture is not another one.
struct Picture
{
    std::uint64_t pts_us = 0;
    std::uint64_t at_us = 0;       // console clock
    unsigned decoder = 0, run = 0; // as in Unit
};
// One AAC frame the sound decoder was given.
struct Sound
{
    unsigned channels = 0;
    std::uint64_t at_us = 0;
};

// What is still held: all zero once a playback has ended.
struct Held
{
    int video_decoders = 0, compute_queues = 0, sound_decoders = 0, sound_ports = 0;
    int direct_memory = 0, mappings = 0, modules = 0, threads = 0, displays = 0;
    int network_pools = 0;
};

void Reset();
std::vector<Unit> Units();
std::vector<Picture> Pictures();
std::vector<Sound> Sounds();
std::size_t PictureCount();
Picture LastPicture(); // all zero when there was none
Held Resources();
// Things the player did that the console would not have accepted; empty when all is well.
std::vector<std::string> Violations();
std::vector<std::string> Log(); // the diagnostic log and the console's debug output
bool Logged(const std::string &text);

// The decoder refuses its next access unit with this code.
void FailNextDecode(std::int32_t result);
// The controller: a press for the player to read.
void Press(iptv_input_action_t action);
// The menu's tuning screen, up until the first picture as in the released app.
void ShowTuningScreen();
// Where the player's own files go, by name: apart for each run of the test program.
std::string DataFile(const std::string &name);

} // namespace console
