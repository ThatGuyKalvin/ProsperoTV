// ProsperoTV - The PC's stand-ins for the console: keyboard, network, clock.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "tv/platform.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace host
{

// What the next keyboard request is answered with at the next poll. The
// answer is used once; with none set, a request stays open (as when the
// player has not typed yet) until cancel_keyboard().
void set_keyboard_text(const std::string &text);
void cancel_keyboard();
// How many requests the keyboard has had, and the title of the last one.
int keyboard_requests();
const std::string &keyboard_title();
// The request that is open now, for a stand-in a person types into (host/live).
struct KeyboardPrompt
{
    int id = 0; // its number: a late answer to an earlier request is told apart by it
    std::string title, placeholder, initial;
    unsigned max_characters = 0;
    bool password = false;
};
bool keyboard_prompt(KeyboardPrompt *prompt);
void set_keyboard_available(bool available);
// The keyboard says busy whatever is cancelled, as one that never closes would.
void set_keyboard_stuck(bool stuck);

// The stand-in network: every download answers with this file, after this
// long, or fails when `reachable` is false.
void set_network(bool reachable, const std::string &playlist_path, unsigned delay_ms = 0);
// An exact URL's response, for sources with distinct catalog and guide endpoints.
void set_network_response(const std::string &url, const std::string &file);
// The size of the pieces a list arrives in (0: as on the console).
void set_network_piece(std::size_t bytes);
// An address fails as the console would: -10006 name not found, -10007 refused, -10028 timeout.
void set_host_down(const std::string &base, bool down, int native_error = -10007);
// Every request to the address answers with this HTTP error (0 clears).
void set_host_status(const std::string &base, int http_status);
// How an address (or one exact URL) answers a request that asks for gzip: plain anyway, in gzip
// (handed over decoded, as libcurl does), in gzip that cannot be decoded (after `after` bytes of a
// list), or inflating past libcurl's pause buffer. A request that does not ask gets plain.
enum class Encoding
{
    identity,
    gzip,
    broken,
    bomb
};
void serve_encoding(const std::string &base, Encoding encoding, std::size_t after = 0);
// URLs on `to` get the responses set for `from`.
void mirror_responses(const std::string &from, const std::string &to);
// How many downloads were asked for.
int fetch_count();
// Artwork connections (platform::art_connection_open) since reset(): how many were opened and
// closed, the transfers each one made, the connect timeout last asked for, every URL, and the
// body bytes handed over.
struct ArtConnections
{
    unsigned opened = 0, closed = 0;
    std::vector<unsigned> transfers;
    unsigned connect_timeout_ms = 0;
    std::vector<std::string> urls;
    std::size_t delivered = 0;
};
ArtConnections art_connections();
// Artwork answers to `url` wait this long before their first byte; "" is every other one
// (unset: the network's delay). reset() clears them.
void set_art_delay(const std::string &url, unsigned delay_ms);
// Artwork answers come without a Content-Length (true) or with one (the default).
void serve_art_unsized(bool unsized);
// The app comes with no list of its own: this gives a data folder the
// playlist a person would add, at kPlaylistUrl, and makes it the one in use.
inline constexpr char kPlaylistUrl[] = "https://playlist.example.invalid/list.m3u";
void add_playlist_source(const std::string &data_dir);
struct RequestRecord
{
    std::string url, cookie, authorization;
    std::string user_agent{}, referrer{}, extra_headers{};
    bool accept_gzip = false;
};
std::vector<RequestRecord> requests();
// How many bytes of lists were handed over, all downloads together.
std::size_t delivered_bytes();

// The clock the logic sees (seconds since 1970); 0 is the PC's own clock.
void set_unix_time(std::uint64_t seconds);
void set_monotonic_us(std::uint64_t microseconds);
// Each reply's first bytes take this long: the monotonic clock jumps by it (0: no stall).
void set_body_stall_us(std::uint64_t microseconds);

// Another clock for sleeps, times and workers; the walk has a simulated one (walk_clock.hpp).
// Null: real time. Set it while no worker runs; reset() leaves it alone. A time set above wins.
class Clock
{
  public:
    virtual ~Clock() = default;
    virtual void *thread_start(void *(*entry)(void *), void *argument, std::size_t stack_bytes) = 0;
    virtual int thread_join(void *thread) = 0;
    virtual int thread_detach(void *thread) = 0;
    virtual void sleep_ms(unsigned milliseconds) = 0;
    virtual std::uint64_t unix_time() = 0;
    virtual std::uint64_t monotonic_us() = 0;
};
void set_clock(Clock *clock);

// Holds the next worker of this name at a point until release_workers(). transfer ignores
// cancellation; silent ends when its owner's request is aborted (or after 5 s, too late);
// network_end is with the transfer done and the network not yet left; network_left is just off
// it, before the save; saving is past stopping as well, before anything is written.
enum class HoldAt
{
    start,
    transfer,
    silent,
    network_end,
    network_left,
    saving,
};
void hold_worker(const std::string &name, HoldAt at);
bool worker_held();
void release_workers();
// Any number of holds at once, at a job's checkpoint (ptv::jobs::checkpoint): the job's name
// and point; id 0 is any instance; the first `skip` passes go by; until_cancelled ends the hold
// once the job's cancel flag is set (or after 5 s). Each holds one pass, then is spent.
// The points hold_worker() uses: start, network.transfer, network.silent, network.end,
// network.left, save.begin. A scheduler job's "start" is one pass for each hold: one with no id
// holds before the job's trampoline, one with the job's id inside it.
struct Hold
{
    std::string job, point;
    std::uint64_t id = 0;
    unsigned skip = 0;
    bool until_cancelled = false;
};
unsigned hold(const Hold &hold);
bool held(unsigned hold);
void release(unsigned hold);
// The checkpoints scheduler jobs passed since reset(), their own (with an id), in order.
struct Pass
{
    std::string job, point;
    std::uint64_t id = 0;
};
std::vector<Pass> checkpoints_passed();
unsigned cancels(); // calls of network_cancel()
// Runs once, on the thread of the next network_cancel(), before it aborts anything.
void on_next_cancel(std::function<void()> call);
// What heap_live_bytes() and heap_capacity_bytes() answer (both 0 after reset()).
void set_heap(std::size_t live, std::size_t capacity);
// Network users counted now (NetworkInit without its NetworkShutdown).
unsigned network_users();
// Threads started with no Clock set, since reset(): their names and stacks.
struct StartedThread
{
    std::string name;
    std::size_t stack_bytes = 0;
};
std::vector<StartedThread> started_threads();
// The next thread_detach() fails and keeps the thread joinable.
void fail_next_detach();
// The next thread_start() of a thread with this name fails, as when the console has no thread.
void fail_next_thread_start(const std::string &name);
unsigned joins(); // calls of thread_join() since reset()
// The most workers between network_init() and network_shutdown() at once since reset().
unsigned most_networks();
// The network up for a test's own fetch, as a worker's network_init() brings it up:
// a fetch with no network user fails with not_initialized, as on the console.
struct NetworkScope
{
    NetworkScope();
    ~NetworkScope();
    NetworkScope(const NetworkScope &) = delete;
    NetworkScope &operator=(const NetworkScope &) = delete;
};

// The stand-in update. offer_update: what the next update_take() answers,
// once. set_update_progress: what update_poll() answers from now on.
// refuse_update: update_begin() (or update_apply()) says no.
void offer_update(const ptv::platform::UpdateOffer &offer);
void set_update_progress(const ptv::platform::UpdateProgress &progress);
void refuse_update(bool begin, bool apply);
// How often each was asked for since reset().
struct UpdateCalls
{
    int begin = 0;
    int cancel = 0;
    int apply = 0;
    int finish = 0;
};
UpdateCalls update_calls();

// Forgets everything above (between tests).
void reset();

} // namespace host
