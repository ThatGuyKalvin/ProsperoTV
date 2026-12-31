// ProsperoTV - The PC's stand-ins for the console: keyboard, network, clock.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "host_platform.hpp"

#include "iptv_ime.h"
#include "iptv_network_users.h"
#include "iptv_origin.h"
#include "iptv_source_state.h"
#include "tv/platform.hpp"
#include "tv/workers.hpp"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <utility>

namespace
{

struct Keyboard
{
    bool available = true;
    bool ready = false;
    bool pending = false;
    bool has_answer = false;
    bool stuck = false;
    std::string answer;
    std::string title, placeholder, initial;
    unsigned max_characters = 0;
    bool password = false;
    int requests = 0;
    iptv_ime_result_fn callback = nullptr;
    void *user_data = nullptr;
};

struct ActiveRequest
{
    const void *owner = nullptr;
    std::atomic<bool> aborted{false};
};

struct Network
{
    std::mutex mutex;
    bool reachable = false;
    std::string playlist_path;
    std::unordered_map<std::string, std::string> responses;
    std::vector<host::RequestRecord> requests;
    std::vector<std::pair<std::string, int>> down, statuses;
    std::vector<std::pair<std::string, std::string>> mirrors;
    struct Encoded
    {
        std::string base;
        host::Encoding encoding;
        std::size_t after;
    };
    std::vector<Encoded> encodings; // the last that matches wins
    unsigned delay_ms = 0;
    std::size_t piece_bytes = iptv::http::kListPieceBytes;
    std::vector<struct ActiveRequest *> active; // under the mutex, as the console keeps them
    std::atomic<int> fetches{0};
    std::atomic<std::size_t> delivered{0};
};

struct Update
{
    bool offered = false;
    ptv::platform::UpdateOffer offer;
    ptv::platform::UpdateProgress progress;
    bool refuse_begin = false;
    bool refuse_apply = false;
    bool begun = false;
    host::UpdateCalls calls;
};

Keyboard g_keyboard;
Network g_network;
host::ArtConnections g_art; // under g_network.mutex
bool g_art_unsized = false; // under g_network.mutex
std::map<std::string, unsigned> g_art_delays; // under g_network.mutex; "" for every other
Update g_update;
// 0: the PC's own clock. The catalog store stamps its files with that clock,
// so a test moves this one forward from it.
std::atomic<std::uint64_t> g_unix_time{0};
std::atomic<std::uint64_t> g_monotonic_us{0};
std::atomic<std::uint64_t> g_body_stall_us{0};
std::atomic<std::size_t> g_heap_live{0}, g_heap_capacity{0};
host::Clock *g_clock = nullptr;

// Holds by job, point and instance: several at once, each let go on its own.
struct Armed
{
    host::Hold spec;
    unsigned number = 0;
    bool legacy = false; // hold_worker(): replaced by the next one until it holds
    bool holding = false, released = false;
    unsigned passes = 0;
};
struct Holds
{
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<Armed> holds;
    unsigned next = 1;
    std::vector<host::Pass> passed; // checkpoints_passed()
};
Holds g_holds;
thread_local std::string t_worker;
// The host passed "start" for this thread and its job has not passed it yet (see run_worker).
thread_local bool t_start_unclaimed = false;

const char *point_of(host::HoldAt at)
{
    switch (at)
    {
    case host::HoldAt::start:
        return "start";
    case host::HoldAt::transfer:
        return "network.transfer";
    case host::HoldAt::silent:
        return "network.silent";
    case host::HoldAt::network_end:
        return "network.end";
    case host::HoldAt::network_left:
        return "network.left";
    case host::HoldAt::saving:
        return "save.begin";
    }
    return "";
}

Armed *find_hold(unsigned number)
{
    for (auto &hold : g_holds.holds)
        if (hold.number == number)
            return &hold;
    return nullptr;
}

// The test's checkpoint hook: the first hold armed for this pass holds the worker here until it
// is let go. An until_cancelled hold also ends when its owner cancels, or after five seconds, for
// the test to fail instead of hanging.
void pass_checkpoint(const char *job, const char *point, std::uint64_t id,
                     const std::atomic<bool> *cancelled)
{
    // A scheduler job's thread passes "start" twice: the host's, with no id, then the job's, with
    // its id. Each hold sees one of them: one with no id the first, one with an id the second.
    const bool second_start = id != 0 && t_start_unclaimed && std::string_view(point) == "start";
    if (second_start)
        t_start_unclaimed = false;
    std::unique_lock lock(g_holds.mutex);
    if (id != 0)
        g_holds.passed.push_back({job, point, id});
    unsigned number = 0;
    for (auto &hold : g_holds.holds)
    {
        if (hold.holding || hold.released || hold.spec.job != job || hold.spec.point != point ||
            (hold.spec.id != 0 && hold.spec.id != id) || (second_start && hold.spec.id == 0))
            continue;
        if (hold.passes++ < hold.spec.skip)
            continue;
        hold.holding = true;
        number = hold.number;
        break;
    }
    if (number == 0)
        return;
    const Armed *hold = find_hold(number);
    const bool until_cancelled = hold->spec.until_cancelled;
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (;;)
    {
        hold = find_hold(number);
        if (hold == nullptr || hold->released)
            break;
        if (until_cancelled && ((cancelled != nullptr && cancelled->load()) ||
                                std::chrono::steady_clock::now() >= until))
            break;
        if (until_cancelled)
            g_holds.changed.wait_for(lock, std::chrono::milliseconds(2));
        else
            g_holds.changed.wait(lock);
    }
    if (auto *ended = find_hold(number))
    {
        ended->holding = false;
        ended->released = true;
    }
}

void pass_hold(host::HoldAt at)
{
    ptv::jobs::checkpoint(t_worker.c_str(), point_of(at));
}

[[maybe_unused]] const bool g_hooked = (ptv::jobs::set_checkpoint_hook(pass_checkpoint), true);

std::atomic<unsigned> g_cancels{0};
std::mutex g_cancel_hook_mutex;
std::function<void()> g_cancel_hook;
std::atomic<unsigned> g_joins{0};
std::atomic<bool> g_fail_detach{false};
std::mutex g_fail_start_mutex;
std::string g_fail_start; // the next thread_start() of this name fails
std::mutex g_started_mutex;
std::vector<host::StartedThread> g_started;
std::atomic<unsigned> g_networks{0}, g_most_networks{0};
thread_local bool t_left_network = false;
// As the console's HTTP template: up from the first NetworkInit() to the last NetworkShutdown().
std::atomic<bool> g_network_up{false};

// The stand-in's own count, as iptv_http.cpp keeps the console's.
iptv::http::NetworkUsers g_network_users;

// iptv::http::NetworkInit/NetworkShutdown, as the console counts them.
iptv::http::Status network_up()
{
    return g_network_users.Acquire(
        []
        {
            g_network_up.store(true);
            return iptv::http::Status::ok;
        });
}

void network_down()
{
    if (!g_network_users.Release([] { g_network_up.store(false); }))
        std::fprintf(stderr, "[network] a shutdown with no user left was ignored\n");
}

// A request on the list of those an owner may have aborted.
struct Active
{
    ActiveRequest request;
    explicit Active(const iptv::http::RequestControl *control)
    {
        request.owner = control ? control->owner : nullptr;
        const std::lock_guard<std::mutex> lock(g_network.mutex);
        g_network.active.push_back(&request);
    }
    ~Active()
    {
        const std::lock_guard<std::mutex> lock(g_network.mutex);
        std::erase(g_network.active, &request);
    }
    bool cancelled(const iptv::http::RequestControl *control) const
    {
        return request.aborted.load() ||
               (control && control->cancelled && control->cancelled(control->context));
    }
};

// A server that says nothing: only an abort of this very request, or the test, ends the wait;
// a missing abort ends it after five seconds, for the test to fail instead of hanging.
void pass_blocked(const ActiveRequest &request)
{
    ptv::jobs::checkpoint(t_worker.c_str(), point_of(host::HoldAt::silent), 0, &request.aborted);
}

struct Worker
{
    void *(*entry)(void *);
    void *argument;
    std::string name;
};
void *run_worker(void *self)
{
    const std::unique_ptr<Worker> worker(static_cast<Worker *>(self));
    t_worker = worker->name;
    t_left_network = false;
    pass_hold(host::HoldAt::start);
    t_start_unclaimed = true; // a scheduler job passes it again, with its id

    return worker->entry(worker->argument);
}

// A slow reply: the clock moves on once its first bytes are in.
void stall_body()
{
    if (const auto stall = g_body_stall_us.load())
        g_monotonic_us.store(ptv::platform::monotonic_us() + stall);
}

void record_request(const char *url, const iptv::http::RequestHeaders *headers)
{
    const std::lock_guard<std::mutex> lock(g_network.mutex);
    g_network.requests.push_back({url ? url : "", headers && headers->cookie ? headers->cookie : "",
                                  headers && headers->authorization ? headers->authorization : "",
                                  headers && headers->user_agent ? headers->user_agent : "",
                                  headers && headers->referrer ? headers->referrer : "",
                                  headers && headers->extra_headers ? headers->extra_headers : "",
                                  headers && headers->accept_gzip});
}

// What the stand-in answers a URL with: a file, or a failure of its address. Holds the lock.
struct Answer
{
    std::string path;
    int native_error = 0, http_status = 0;
    host::Encoding encoding = host::Encoding::identity;
    std::size_t broken_after = 0;
};
Answer answer_for(const char *url)
{
    Answer answer{g_network.playlist_path};
    const std::string target = url ? url : "";
    for (const auto &rule : g_network.encodings)
        if (target == rule.base || iptv::UrlOnBase(target, rule.base) != std::string::npos)
        {
            answer.encoding = rule.encoding;
            answer.broken_after = rule.after;
        }
    for (const auto &[base, native] : g_network.down)
        if (iptv::UrlOnBase(target, base) != std::string::npos)
            answer.native_error = native;
    for (const auto &[base, status] : g_network.statuses)
        if (iptv::UrlOnBase(target, base) != std::string::npos)
            answer.http_status = status;
    if (g_network.responses.contains(target))
        answer.path = g_network.responses.at(target);
    else
        for (const auto &[from, to] : g_network.mirrors)
        {
            std::string original;
            if (iptv::RebaseUrl(target, to, from, &original) &&
                g_network.responses.contains(original))
            {
                answer.path = g_network.responses.at(original);
                break;
            }
        }
    return answer;
}

void request(const char *initial, const char *title, const char *placeholder,
             unsigned max_characters, bool password, iptv_ime_result_fn callback, void *user_data)
{
    // As the console: nothing opens past its buffer.
    if (!g_keyboard.ready || g_keyboard.pending || g_keyboard.stuck || max_characters == 0 ||
        max_characters > IPTV_IME_BUFFER_CHARACTERS)
        return;
    g_keyboard.pending = true;
    g_keyboard.title = title != nullptr ? title : "";
    g_keyboard.placeholder = placeholder != nullptr ? placeholder : "";
    g_keyboard.initial = initial != nullptr ? initial : "";
    g_keyboard.max_characters = max_characters;
    g_keyboard.password = password;
    g_keyboard.callback = callback;
    g_keyboard.user_data = user_data;
    ++g_keyboard.requests;
}

} // namespace

namespace host
{

void set_keyboard_text(const std::string &text)
{
    g_keyboard.answer = text;
    g_keyboard.has_answer = true;
}

void cancel_keyboard()
{
    g_keyboard.pending = false;
    g_keyboard.has_answer = false;
}

int keyboard_requests()
{
    return g_keyboard.requests;
}

const std::string &keyboard_title()
{
    return g_keyboard.title;
}

bool keyboard_prompt(KeyboardPrompt *prompt)
{
    if (!g_keyboard.pending)
        return false;
    *prompt = {g_keyboard.requests, g_keyboard.title,          g_keyboard.placeholder,
               g_keyboard.initial,  g_keyboard.max_characters, g_keyboard.password};
    return true;
}

void set_keyboard_stuck(bool stuck)
{
    g_keyboard.stuck = stuck;
}

void set_keyboard_available(bool available)
{
    g_keyboard.available = available;
}

void set_network(bool reachable, const std::string &playlist_path, unsigned delay_ms)
{
    const std::lock_guard<std::mutex> lock(g_network.mutex);
    g_network.reachable = reachable;
    g_network.playlist_path = playlist_path;
    g_network.delay_ms = delay_ms;
}

void set_host_down(const std::string &base, bool down, int native_error)
{
    const std::lock_guard<std::mutex> lock(g_network.mutex);
    std::erase_if(g_network.down, [&](const auto &rule) { return rule.first == base; });
    if (down)
        g_network.down.emplace_back(base, native_error);
}

void set_host_status(const std::string &base, int http_status)
{
    const std::lock_guard<std::mutex> lock(g_network.mutex);
    std::erase_if(g_network.statuses, [&](const auto &rule) { return rule.first == base; });
    if (http_status != 0)
        g_network.statuses.emplace_back(base, http_status);
}

void serve_encoding(const std::string &base, Encoding encoding, std::size_t after)
{
    const std::lock_guard<std::mutex> lock(g_network.mutex);
    std::erase_if(g_network.encodings, [&](const auto &rule) { return rule.base == base; });
    g_network.encodings.push_back({base, encoding, after});
}

void mirror_responses(const std::string &from, const std::string &to)
{
    const std::lock_guard<std::mutex> lock(g_network.mutex);
    g_network.mirrors.emplace_back(from, to);
}

void set_network_piece(std::size_t bytes)
{
    const std::lock_guard<std::mutex> lock(g_network.mutex);
    g_network.piece_bytes = bytes != 0 ? bytes : iptv::http::kListPieceBytes;
}

void set_network_response(const std::string &url, const std::string &file)
{
    const std::lock_guard<std::mutex> lock(g_network.mutex);
    g_network.responses[url] = file;
}

int fetch_count()
{
    return g_network.fetches.load();
}

void set_art_delay(const std::string &url, unsigned delay_ms)
{
    const std::lock_guard<std::mutex> lock(g_network.mutex);
    g_art_delays[url] = delay_ms;
}

void serve_art_unsized(bool unsized)
{
    const std::lock_guard<std::mutex> lock(g_network.mutex);
    g_art_unsized = unsized;
}

ArtConnections art_connections()
{
    const std::lock_guard<std::mutex> lock(g_network.mutex);
    return g_art;
}

std::vector<RequestRecord> requests()
{
    const std::lock_guard<std::mutex> lock(g_network.mutex);
    return g_network.requests;
}

std::size_t delivered_bytes()
{
    return g_network.delivered.load();
}

void set_unix_time(std::uint64_t seconds)
{
    g_unix_time.store(seconds);
}

void set_monotonic_us(std::uint64_t microseconds)
{
    g_monotonic_us.store(microseconds);
}

void set_body_stall_us(std::uint64_t microseconds)
{
    g_body_stall_us.store(microseconds);
}

void set_clock(Clock *clock)
{
    g_clock = clock;
}

unsigned hold(const Hold &spec)
{
    const std::lock_guard lock(g_holds.mutex);
    const unsigned number = g_holds.next++;
    g_holds.holds.push_back({spec, number});
    return number;
}

bool held(unsigned number)
{
    const std::lock_guard lock(g_holds.mutex);
    const auto *hold = find_hold(number);
    return hold != nullptr && hold->holding && !hold->released;
}

void release(unsigned number)
{
    const std::lock_guard lock(g_holds.mutex);
    if (auto *hold = find_hold(number))
        hold->released = true;
    g_holds.changed.notify_all();
}

void hold_worker(const std::string &name, HoldAt at)
{
    const std::lock_guard lock(g_holds.mutex);
    std::erase_if(g_holds.holds,
                  [](const Armed &hold) { return hold.legacy && !hold.holding && !hold.released; });
    Hold spec{name, point_of(at)};
    spec.until_cancelled = at == HoldAt::silent;
    g_holds.holds.push_back({spec, g_holds.next++, true});
}

bool worker_held()
{
    const std::lock_guard lock(g_holds.mutex);
    return std::any_of(g_holds.holds.begin(), g_holds.holds.end(),
                       [](const Armed &hold) { return hold.holding && !hold.released; });
}

void release_workers()
{
    const std::lock_guard lock(g_holds.mutex);
    // A held worker still looks for its hold; it finds it let go.
    std::erase_if(g_holds.holds, [](const Armed &hold) { return !hold.holding; });
    for (auto &hold : g_holds.holds)
        hold.released = true;
    g_holds.changed.notify_all();
}

std::vector<Pass> checkpoints_passed()
{
    const std::lock_guard lock(g_holds.mutex);
    return g_holds.passed;
}

unsigned cancels()
{
    return g_cancels.load();
}

void on_next_cancel(std::function<void()> call)
{
    const std::lock_guard lock(g_cancel_hook_mutex);
    g_cancel_hook = std::move(call);
}

void set_heap(std::size_t live, std::size_t capacity)
{
    g_heap_live.store(live);
    g_heap_capacity.store(capacity);
}

unsigned network_users()
{
    return g_network_users.Users();
}

std::vector<StartedThread> started_threads()
{
    const std::lock_guard lock(g_started_mutex);
    return g_started;
}

void fail_next_detach()
{
    g_fail_detach.store(true);
}

void fail_next_thread_start(const std::string &name)
{
    const std::lock_guard lock(g_fail_start_mutex);
    g_fail_start = name;
}

unsigned joins()
{
    return g_joins.load();
}

unsigned most_networks()
{
    return g_most_networks.load();
}

NetworkScope::NetworkScope()
{
    (void)network_up(); // no worker: not counted in most_networks(), no hold points
}

NetworkScope::~NetworkScope()
{
    network_down();
}

void offer_update(const ptv::platform::UpdateOffer &offer)
{
    g_update.offer = offer;
    g_update.offered = true;
}

void set_update_progress(const ptv::platform::UpdateProgress &progress)
{
    g_update.progress = progress;
}

void refuse_update(bool begin, bool apply)
{
    g_update.refuse_begin = begin;
    g_update.refuse_apply = apply;
}

UpdateCalls update_calls()
{
    return g_update.calls;
}

void add_playlist_source(const std::string &data_dir)
{
    (void)iptv::SaveCustomSourceUrl(data_dir + "/iptv-custom-source-v1.txt", kPlaylistUrl);
    (void)iptv::SaveActiveSource(data_dir + "/iptv-active-source-v1.txt", iptv::SourceKind::Custom);
}

void reset()
{
    release_workers();
    set_heap(0, 0);
    {
        const std::lock_guard lock(g_holds.mutex);
        g_holds.passed.clear();
    }
    g_most_networks.store(0);
    g_joins.store(0);
    g_fail_detach.store(false);
    fail_next_thread_start({});
    on_next_cancel({});
    {
        const std::lock_guard lock(g_started_mutex);
        g_started.clear();
    }
    if (const unsigned left = g_network_users.Users(); left != 0)
        std::fprintf(stderr,
                     "host::reset(): LEAK: %u network user(s) left: a network_init() with no "
                     "network_shutdown(), or a worker still running\n",
                     left);
    else
        g_network_up.store(false);
    g_keyboard = {};
    g_update = {};
    set_network(false, "", 0);
    {
        const std::lock_guard<std::mutex> lock(g_network.mutex);
        g_network.responses.clear();
        g_network.requests.clear();
        g_network.down.clear();
        g_network.statuses.clear();
        g_network.mirrors.clear();
        g_network.encodings.clear();
        g_art = {};
        g_art_unsized = false;
        g_art_delays.clear();
    }
    set_network_piece(0);
    g_network.fetches.store(0);
    g_network.delivered.store(0);
    g_unix_time.store(0);
    g_monotonic_us.store(0);
    g_body_stall_us.store(0);
}

} // namespace host

// ---- the console keyboard ----------------------------------------------------

extern "C" bool iptv_ime_init(void)
{
    g_keyboard.ready = g_keyboard.available;
    return g_keyboard.ready;
}

extern "C" void iptv_ime_request(const char *initial, iptv_ime_result_fn callback, void *user_data)
{
    request(initial, "Search ProsperoTV", "Name, country, language, or category",
            IPTV_IME_MAX_TEXT_CHARACTERS, false, callback, user_data);
}

extern "C" void iptv_ime_request_prompt(const char *initial, const char *title,
                                        const char *placeholder, unsigned max_characters,
                                        iptv_ime_result_fn callback, void *user_data)
{
    request(initial, title, placeholder, max_characters, false, callback, user_data);
}

extern "C" void iptv_ime_request_password(const char *title, const char *placeholder,
                                          unsigned max_characters, iptv_ime_result_fn callback,
                                          void *user_data)
{
    request(nullptr, title, placeholder, max_characters, true, callback, user_data);
}

extern "C" void iptv_ime_poll(void)
{
    if (!g_keyboard.pending || !g_keyboard.has_answer)
        return;
    g_keyboard.pending = false;
    g_keyboard.has_answer = false;
    const std::string answer = g_keyboard.answer;
    if (g_keyboard.callback != nullptr)
        g_keyboard.callback(answer.c_str(), g_keyboard.user_data);
}

extern "C" bool iptv_ime_busy(void)
{
    return g_keyboard.pending || g_keyboard.stuck;
}

extern "C" void iptv_ime_cancel(void)
{
    g_keyboard.pending = false;
}

extern "C" void iptv_ime_shutdown(void)
{
    g_keyboard.pending = false;
    g_keyboard.ready = false;
}

// ---- threads, clock and network -------------------------------------------------

namespace ptv::platform
{

void *thread_start(void *(*entry)(void *), void *argument, std::size_t stack_bytes,
                   const char *name)
{
    {
        const std::lock_guard lock(g_fail_start_mutex);
        if (!g_fail_start.empty() && name && g_fail_start == name)
        {
            g_fail_start.clear();
            return nullptr;
        }
    }
    if (g_clock != nullptr)
        return g_clock->thread_start(entry, argument, stack_bytes);
    pthread_attr_t attributes;
    if (pthread_attr_init(&attributes) != 0)
        return nullptr;
    pthread_attr_setstacksize(&attributes, stack_bytes);
    auto *thread = new pthread_t;
    auto *worker = new Worker{entry, argument, name ? name : ""};
    const int result = pthread_create(thread, &attributes, run_worker, worker);
    pthread_attr_destroy(&attributes);
    if (result != 0)
    {
        delete worker;
        delete thread;
        return nullptr;
    }
    {
        const std::lock_guard lock(g_started_mutex);
        g_started.push_back({name ? name : "", stack_bytes});
    }
    return thread;
}

int thread_join(void *thread)
{
    ptv::jobs::blocking(ptv::jobs::Block::join, "thread_join");
    g_joins.fetch_add(1);
    if (g_clock != nullptr)
        return g_clock->thread_join(thread);
    auto *handle = static_cast<pthread_t *>(thread);
    const int result = pthread_join(*handle, nullptr);
    if (result == 0)
        delete handle;
    return result;
}

int thread_detach(void *thread)
{
    if (g_clock != nullptr)
        return g_clock->thread_detach(thread);
    if (g_fail_detach.exchange(false))
        return 22; // EINVAL, and still joinable
    auto *handle = static_cast<pthread_t *>(thread);
    const int result = pthread_detach(*handle);
    delete handle;
    return result;
}

void sleep_ms(unsigned milliseconds)
{
    ptv::jobs::blocking(ptv::jobs::Block::sleep, "sleep_ms");
    if (g_clock != nullptr)
        return g_clock->sleep_ms(milliseconds);
    std::this_thread::sleep_for(std::chrono::milliseconds(milliseconds));
}

std::uintptr_t current_thread()
{
    static_assert(sizeof(pthread_t) <= sizeof(std::uintptr_t));
    const pthread_t self = pthread_self();
    std::uintptr_t id = 0;
    std::memcpy(&id, &self, sizeof(self));
    return id;
}

bool same_thread(std::uintptr_t first, std::uintptr_t second)
{
    pthread_t one{}, other{};
    std::memcpy(&one, &first, sizeof(one));
    std::memcpy(&other, &second, sizeof(other));
    return pthread_equal(one, other) != 0;
}

bool calendar_time(std::uint64_t seconds, bool local, std::tm &result)
{
    if (seconds > std::uint64_t(std::numeric_limits<std::time_t>::max()))
        return false;
    static std::mutex calendar_mutex;
    const std::lock_guard lock(calendar_mutex);
    const auto stamp = static_cast<std::time_t>(seconds);
    const auto *converted = local ? std::localtime(&stamp) : std::gmtime(&stamp);
    if (!converted)
        return false;
    result = *converted;
    return true;
}

std::uint64_t unix_time()
{
    // The time a worker puts on what it saves, asked for once it may no longer be stopped.
    if (t_left_network)
        pass_hold(host::HoldAt::saving);
    const std::uint64_t set = g_unix_time.load();
    if (set == 0 && g_clock != nullptr)
        return g_clock->unix_time();
    return set != 0 ? set : static_cast<std::uint64_t>(std::time(nullptr));
}

std::size_t heap_live_bytes()
{
    return g_heap_live.load(); // the PC has no bounded heap of its own: 0 unless a test sets one
}
std::size_t heap_capacity_bytes()
{
    return g_heap_capacity.load();
}

std::uint64_t monotonic_us()
{
    // A list's save measures itself from the moment its worker is off the network.
    if (t_left_network)
        pass_hold(host::HoldAt::network_left);
    const auto set = g_monotonic_us.load();
    if (set != 0)
        return set;
    if (g_clock != nullptr)
        return g_clock->monotonic_us();
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

iptv::http::Status network_init()
{
    (void)network_up();
    const unsigned now = g_networks.fetch_add(1) + 1;
    for (unsigned most = g_most_networks.load();
         now > most && !g_most_networks.compare_exchange_weak(most, now);)
    {
    }
    return iptv::http::Status::ok;
}

void network_shutdown()
{
    pass_hold(host::HoldAt::network_end);
    g_networks.fetch_sub(1);
    network_down();
    t_left_network = true;
}

// As on the console: only what is active now, and only this owner's.
void network_cancel(const void *owner)
{
    if (!owner)
        return;
    g_cancels.fetch_add(1);
    std::function<void()> hook;
    {
        const std::lock_guard lock(g_cancel_hook_mutex);
        hook = std::exchange(g_cancel_hook, {});
    }
    if (hook)
        hook();
    const std::lock_guard<std::mutex> lock(g_network.mutex);
    for (auto *request : g_network.active)
        if (request->owner == owner)
            request->aborted.store(true);
}

struct ArtConnection
{
    unsigned number = 0;
};

ArtConnection *art_connection_open()
{
    const std::lock_guard<std::mutex> lock(g_network.mutex);
    g_art.transfers.push_back(0);
    return new ArtConnection{g_art.opened++};
}

void art_connection_close(ArtConnection *connection)
{
    if (!connection)
        return;
    {
        const std::lock_guard<std::mutex> lock(g_network.mutex);
        ++g_art.closed;
    }
    delete connection;
}

// As the console's curl would end: an unreachable network or a down address cannot connect
// (-10028 times out), a status set for the address answers with it (and the URL's file, if it
// has one, as the body), an unknown URL is a 404 with no body.
ArtTransfer art_transfer(ArtConnection *connection, const char *url, unsigned connect_timeout_ms,
                         unsigned, ArtSink sink, void *sink_context,
                         const iptv::http::RequestControl *control)
{
    using End = ArtTransfer::End;
    if (!connection || !url)
        return {End::failed, 0};
    Answer answer;
    bool reachable = false, known = false, sized = true;
    unsigned delay = 0;
    {
        const std::lock_guard<std::mutex> lock(g_network.mutex);
        // A connection opened before reset() counts again from there.
        if (connection->number >= g_art.transfers.size())
            g_art.transfers.resize(connection->number + 1);
        ++g_art.transfers[connection->number];
        g_art.connect_timeout_ms = connect_timeout_ms;
        g_art.urls.emplace_back(url);
        reachable = g_network.reachable;
        answer = answer_for(url);
        known = g_network.responses.contains(url);
        delay = g_network.delay_ms;
        if (const auto own = g_art_delays.find(url); own != g_art_delays.end())
            delay = own->second;
        else if (const auto all = g_art_delays.find(""); all != g_art_delays.end())
            delay = all->second;
        sized = !g_art_unsized;
    }
    const auto cancelled = [&]
    { return control && control->cancelled && control->cancelled(control->context); };
    for (unsigned waited = 0; waited < delay; waited += 5)
    {
        if (cancelled())
            return {End::cancelled, 0};
        sleep_ms(5);
    }
    if (!reachable || answer.native_error == -10006 || answer.native_error == -10007)
        return {End::connect_failed, 0};
    if (answer.native_error != 0)
        return {answer.native_error == -10028 ? End::timed_out : End::failed, 0};
    const int status = answer.http_status != 0 ? answer.http_status : known ? 200 : 404;
    if (!known)
        return {End::done, status};
    auto *file = std::fopen(answer.path.c_str(), "rb");
    if (!file)
        return {End::failed, 0};
    std::vector<std::uint8_t> piece(64u * 1024u);
    ArtTransfer result{End::done, status, sized};
    while (const auto size = std::fread(piece.data(), 1, piece.size(), file))
    {
        if (cancelled())
        {
            result = {End::cancelled, 0};
            break;
        }
        if (!sink(sink_context, piece.data(), size))
        {
            result = {End::stopped, status, sized};
            break;
        }
        const std::lock_guard<std::mutex> lock(g_network.mutex);
        g_art.delivered += size;
    }
    if (result.end == End::done && std::ferror(file))
        result = {End::failed, 0};
    std::fclose(file);
    return result;
}

iptv::http::FetchResult fetch(const char *url, char *buffer, std::size_t capacity,
                              std::size_t max_bytes, const iptv::http::RequestControl *control,
                              const iptv::http::RequestHeaders *headers)
{
    record_request(url, headers);
    g_network.fetches.fetch_add(1);
    pass_hold(host::HoldAt::transfer);
    if (!g_network_up.load())
        return {iptv::http::Status::not_initialized, 0, 0, 0};
    const Active active(control);
    pass_blocked(active.request);
    if (active.request.aborted.load())
        return {iptv::http::Status::cancelled, 0, 0, 0};
    bool reachable = false;
    std::string playlist_path;
    unsigned delay_ms = 0;
    Answer answer;
    {
        const std::lock_guard<std::mutex> lock(g_network.mutex);
        reachable = g_network.reachable;
        answer = answer_for(url);
        playlist_path = answer.path;
        delay_ms = g_network.delay_ms;
    }
    if (capacity != 0)
        buffer[0] = '\0';
    for (unsigned waited = 0; waited < delay_ms; waited += 5)
    {
        if (active.cancelled(control))
            return {iptv::http::Status::cancelled, 0, 0, 0};
        sleep_ms(5);
    }
    if (!reachable)
        return {iptv::http::Status::request_failed, 0, 0, -1};
    if (answer.native_error != 0)
        return {iptv::http::Status::request_failed, 0, 0, answer.native_error};
    if (answer.http_status != 0)
        return {iptv::http::Status::http_status_error, 0, answer.http_status, 0};
    const bool gzip =
        headers && headers->accept_gzip && answer.encoding != host::Encoding::identity;
    if (gzip && answer.encoding == host::Encoding::broken)
        return {iptv::http::Status::read_failed, 0, 200, iptv::http::kBadContentEncoding};
    if (gzip && answer.encoding == host::Encoding::bomb)
        return {iptv::http::Status::response_too_large, 0, 200, iptv::http::kPauseBufferFull};
    const auto encoding =
        gzip ? iptv::http::ContentEncoding::gzip : iptv::http::ContentEncoding::identity;
    std::FILE *file = std::fopen(playlist_path.c_str(), "rb");
    if (file == nullptr)
        return {iptv::http::Status::http_status_error, 0, 404, 0};
    const std::size_t room = capacity != 0 ? capacity - 1u : 0u;
    const std::size_t bytes = std::fread(buffer, 1, room < max_bytes ? room : max_bytes, file);
    const bool more = std::fgetc(file) != EOF;
    std::fclose(file);
    if (capacity != 0)
        buffer[bytes] = '\0';
    if (bytes != 0 && g_body_stall_us.load() != 0)
    {
        stall_body();
        if (active.cancelled(control))
            return {iptv::http::Status::cancelled, bytes, 200, 0};
    }
    if (more)
        return {iptv::http::Status::response_too_large, bytes, 200, 0, encoding};
    return {iptv::http::Status::ok, bytes, 200, 0, encoding};
}

iptv::http::FetchResult fetch_list(const char *url, const iptv::http::ListSink &sink,
                                   std::size_t max_bytes, const iptv::http::RequestControl *control,
                                   const iptv::http::RequestHeaders *headers)
{
    record_request(url, headers);
    g_network.fetches.fetch_add(1);
    pass_hold(host::HoldAt::transfer);
    if (!g_network_up.load())
        return {iptv::http::Status::not_initialized, 0, 0, 0};
    const Active active(control);
    pass_blocked(active.request);
    if (active.request.aborted.load())
        return {iptv::http::Status::cancelled, 0, 0, 0};
    bool reachable = false;
    std::string playlist_path;
    unsigned delay_ms = 0;
    std::size_t piece_bytes = 0;
    Answer answer;
    {
        const std::lock_guard<std::mutex> lock(g_network.mutex);
        reachable = g_network.reachable;
        answer = answer_for(url);
        playlist_path = answer.path;
        delay_ms = g_network.delay_ms;
        piece_bytes = g_network.piece_bytes;
    }
    const auto cancelled = [&]() { return active.cancelled(control); };
    for (unsigned waited = 0; waited < delay_ms; waited += 5)
    {
        if (cancelled())
            return {iptv::http::Status::cancelled, 0, 0, 0};
        sleep_ms(5);
    }
    if (!reachable)
        return {iptv::http::Status::request_failed, 0, 0, -1};
    if (answer.native_error != 0)
        return {iptv::http::Status::request_failed, 0, 0, answer.native_error};
    if (answer.http_status != 0)
        return {iptv::http::Status::http_status_error, 0, answer.http_status, 0};
    const bool gzip =
        headers && headers->accept_gzip && answer.encoding != host::Encoding::identity;
    if (gzip && answer.encoding == host::Encoding::bomb)
        return {iptv::http::Status::response_too_large, 0, 200, iptv::http::kPauseBufferFull};
    // Broken: what comes before `broken_after` arrives, then the decoder fails.
    const bool broken = gzip && answer.encoding == host::Encoding::broken;
    if (broken && answer.broken_after == 0)
        return {iptv::http::Status::read_failed, 0, 200, iptv::http::kBadContentEncoding};
    std::FILE *file = std::fopen(playlist_path.c_str(), "rb");
    if (file == nullptr)
        return {iptv::http::Status::http_status_error, 0, 404, 0};
    // The file comes in pieces, as a download does.
    std::string piece(piece_bytes, '\0');
    std::size_t bytes = 0;
    iptv::http::Status status = iptv::http::Status::ok;
    for (;;)
    {
        if (cancelled())
        {
            status = iptv::http::Status::cancelled;
            break;
        }
        if (broken && bytes >= answer.broken_after)
        {
            std::fclose(file);
            return {iptv::http::Status::read_failed, bytes, 200, iptv::http::kBadContentEncoding,
                    iptv::http::ContentEncoding::gzip};
        }
        const std::size_t read = std::fread(
            piece.data(), 1,
            broken ? std::min(piece.size(), answer.broken_after - bytes) : piece.size(), file);
        if (read == 0)
            break;
        if (read > max_bytes - bytes)
        {
            status = iptv::http::Status::response_too_large;
            break;
        }
        bytes += read;
        g_network.delivered.fetch_add(read);
        if (!sink.write(sink.context, piece.data(), read))
        {
            status = iptv::http::Status::stopped;
            break;
        }
        if (bytes == read)
            stall_body();
    }
    std::fclose(file);
    return {status, bytes, 200, 0,
            gzip ? iptv::http::ContentEncoding::gzip : iptv::http::ContentEncoding::identity};
}

} // namespace ptv::platform

// ---- the update ---------------------------------------------------------------

namespace ptv::platform
{

bool update_take(UpdateOffer *offer)
{
    if (!g_update.offered)
        return false;
    g_update.offered = false;
    if (offer != nullptr)
        *offer = g_update.offer;
    return true;
}

bool update_begin()
{
    ++g_update.calls.begin;
    g_update.begun = !g_update.refuse_begin;
    return g_update.begun;
}

UpdateProgress update_poll()
{
    return g_update.begun ? g_update.progress : UpdateProgress{};
}

void update_cancel()
{
    ++g_update.calls.cancel;
}

bool update_apply()
{
    ++g_update.calls.apply;
    return !g_update.refuse_apply;
}

void update_finish()
{
    ++g_update.calls.finish;
    g_update.begun = false;
}

} // namespace ptv::platform

#include "tv/recording.hpp"
namespace ptv::platform
{
int record_stream(const RecordingInput &input, const iptv::http::ListSink &sink,
                  const iptv::http::RequestControl &control, std::string &error)
{
    iptv::http::RequestHeaders headers{};
    headers.user_agent = input.user_agent.c_str();
    headers.referrer = input.referrer.c_str();
    headers.extra_headers = input.extra_headers.c_str();
    headers.authorization = input.authorization.c_str();
    headers.credential_origin = input.credential_origin.c_str();
    (void)network_up(); // the console's recorder brings the network up itself
    const auto result =
        fetch_list(input.url.c_str(), sink, iptv::http::kMaxListBytes, &control, &headers);
    network_down();
    if (result.status == iptv::http::Status::ok || result.status == iptv::http::Status::cancelled)
        return 0;
    error = "Recording stream failed";
    return -1;
}
} // namespace ptv::platform
