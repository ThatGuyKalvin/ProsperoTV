// ProsperoTV - The diagnostic log: what the app did, written down while the viewer asks for it.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Settings has a switch, off by default. While it is on, the interface, the
// catalog, the player and the calls the decoders make to the system each say
// what they do, one line at a time, and the machine keeps the lines (the
// console: logs/debug-trace.txt, see ps5/src/tv_diag.cpp). The lines are meant
// to be sent to someone else: nothing that identifies the viewer's account
// goes into one (addresses pass through redact_address() first).

#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace ptv::diag
{

// Where a line goes. Called from any thread; the text has no newline.
using Sink = void (*)(const char *line);
void set_sink(Sink sink, std::string_view destination = {});
std::string destination();

// The viewer's switch, and a build's own (a debug build, a scripted run).
void set_enabled(bool enabled);
void set_forced(bool forced);
bool enabled();

// One line, when the log is on. Costs a load and a branch when it is off.
void event(const char *format, ...) __attribute__((format(printf, 1, 2)));

// Kept whatever the switch says (the console's app log), and in the diagnostic log too. For the
// few lines that explain a stall: never an address, a title or an account.
// Returns the sink it replaces.
Sink set_log(Sink sink);
void log(const char *format, ...) __attribute__((format(printf, 1, 2)));

// One such line when what it covers took 250 ms or more.
class Section
{
  public:
    explicit Section(const char *name);
    ~Section();
    Section(const Section &) = delete;
    Section &operator=(const Section &) = delete;
    unsigned elapsed_ms() const;

  private:
    const char *name_;
    std::chrono::steady_clock::time_point started_;
};

// The parts of one frame of the menu loop. poll is the part of update spent in Model::poll;
// other is whatever no mark covers: the fonts, a setting saved, the storage and quit checks, and
// the time from the previous frame's end() to this begin() (a [slow] line written meanwhile).
enum class FramePhase : std::uint8_t
{
    input,
    update,
    poll,
    draw,
    swap,
    other,
    count
};

// Times each frame of a loop, start to start, and log()s one "[slow]" line with the time of each
// phase and the heap for a frame over its budget, or with a phase of work (not swap, which waits
// for the display) over one refresh. log() writes the app log on the calling thread, so there is
// at most one line per min_gap_ms; the next line, or a summary once the gap has passed, says how
// many were left out and the worst of them. A frame of 250 ms or more is always written.
// write= is how long the previous line took to write; that time is in the next frame's other,
// but never makes that frame slow by itself, so the log cannot keep itself going.
// One thread only: the one that calls begin().
class FrameTimer
{
  public:
    using Clock = std::uint64_t (*)();
    using Heap = std::size_t (*)();
    // The menu shows at 60 Hz. A frame of 40 ms or more missed two refreshes or more: the picture
    // was held for three or more. A single miss (33 ms) is left to the frame statistics.
    static constexpr unsigned kBudgetMs = 40;
    static constexpr std::uint64_t kRefreshUs = 16667;
    static constexpr std::uint64_t kAlwaysUs = 250000;

    explicit FrameTimer(Clock now_us, Heap heap_bytes = nullptr, unsigned budget_ms = kBudgetMs,
                        unsigned min_gap_ms = 1000);
    ~FrameTimer();
    FrameTimer(const FrameTimer &) = delete;
    FrameTimer &operator=(const FrameTimer &) = delete;

    // The frame starts, and FramePart adds to it from now on. A clock that reads 0 times nothing.
    void begin();
    // The time since the last mark, or since begin(), was this phase.
    void mark(FramePhase phase);
    // The time since the last mark is not part of the frame (a picture saved for a script).
    void skip();
    // This frame, and the time until the next begin(), are not counted.
    void discard();
    // The rest was other; frame numbers the line.
    void end(std::uint64_t frame);

  private:
    friend class FramePart;
    void check_thread();
    void write(std::uint64_t frame, std::uint64_t total_us);
    void clear_hidden();

    Clock now_;
    Heap heap_;
    std::uint64_t budget_us_;
    std::uint64_t gap_us_;
    bool running_ = false;
    std::uint64_t started_ = 0;
    std::uint64_t marked_ = 0;
    std::uint64_t phases_[static_cast<unsigned>(FramePhase::count)] = {};
    std::uint64_t ended_at_ = 0;   // the last end(), 0 when the next begin() starts afresh
    bool after_line_ = false;      // that end() wrote a line
    std::uint64_t excused_us_ = 0; // this frame's time spent writing the previous line
    std::uint64_t write_us_ = 0;   // the last such time, not yet reported
    bool written_ = false;
    std::uint64_t written_at_ = 0;
    unsigned hidden_ = 0;
    std::uint64_t hidden_worst_us_ = 0;
    std::uint64_t hidden_last_ = 0;
    std::uintptr_t owner_ = 0; // the thread that called first (TV_ASSERT_UI_THREAD)
    bool owned_ = false;
};

// Adds the time it lives to a phase of the frame being timed, if one is (Model::poll inside
// App::update); does nothing otherwise. The frame loop's thread only.
class FramePart
{
  public:
    explicit FramePart(FramePhase phase);
    ~FramePart();
    FramePart(const FramePart &) = delete;
    FramePart &operator=(const FramePart &) = delete;

  private:
    FrameTimer *timer_;
    FramePhase phase_;
    std::uint64_t started_ = 0;
};

} // namespace ptv::diag

// The same for the C sources (the player's backend, the decoder trace).
extern "C" int tv_diag_enabled(void);
extern "C" void tv_diag_line(const char *line);
extern "C" void tv_diag_slow(const char *what, unsigned ms);
