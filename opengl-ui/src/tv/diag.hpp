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
void set_log(Sink sink);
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

} // namespace ptv::diag

// The same for the C sources (the player's backend, the decoder trace).
extern "C" int tv_diag_enabled(void);
extern "C" void tv_diag_line(const char *line);
extern "C" void tv_diag_slow(const char *what, unsigned ms);
