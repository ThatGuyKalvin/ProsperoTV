// ProsperoTV - The catalog's and the player's HTTP calls, on libcurl.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Adapted from ProsperoRadio's radio_http_curl.cpp. Readers on the same
// network session drive one curl multi handle. Each transfer owns its response
// and the reader that opened it decides when to consume or cancel it.

#include "tv_http.h"

#include "iptv_http.h"
#include "tv_http_version.hpp"
#include "update_kit/console_curl.h"

#include <curl/curl.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <poll.h>
#include <pthread.h>
#include <string>
#include <strings.h>
#include <sys/socket.h>
#include <time.h>
#include <utility>
#include <vector>

extern "C" int sceKernelDebugOutText(int channel, const char *text);

namespace
{

constexpr int kSlots = 64;
constexpr int kTemplateBase = 0x1000;
constexpr int kConnectionBase = 0x2000;
constexpr int kRequestBase = 0x3000;
// What a request holds of a body nobody has read yet before the transfer is
// told to wait: a few seconds of a 4K channel.
constexpr std::size_t kHighWater = 8u * 1024u * 1024u;
constexpr int kErrorBase = 10000;

struct Settings
{
    std::string user_agent;
    long resolve_ms = 5000;
    long connect_ms = 5000;
    long receive_ms = 5000;
    bool redirect = false;
};

// The template lasts across playlist refreshes, segments and seeks. Protect
// curl and its callbacks together, never while waiting for network I/O.
struct Session
{
    std::mutex lock;
    tv::http::Versions versions;
    CURLM *multi = curl_multi_init();

    ~Session()
    {
        if (multi)
            curl_multi_cleanup(multi);
    }
};

struct Template
{
    Settings settings;
    std::shared_ptr<Session> session = std::make_shared<Session>();
};

struct Connection
{
    Settings settings;
    std::shared_ptr<Session> session;
};

struct Request
{
    Settings settings;
    std::shared_ptr<Session> session;
    CURL *easy = nullptr;
    curl_slist *header_list = nullptr;
    std::vector<std::pair<std::string, std::string>> headers;
    std::string url;
    std::string origin;
    std::string response_headers;
    std::string body; // received, not yet read: from `taken` on
    std::size_t taken = 0;
    long status = 0;
    CURLcode result = CURLE_OK;
    long version = 0;
    std::int64_t deadline = 0;
    std::size_t high_water = kHighWater;
    bool sent = false;
    bool headers_done = false;
    bool done = false;
    bool paused = false;
    std::atomic<bool> aborted{false};
};

pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;

// The foreground, media reader and optional subtitle reader have independent
// cancellation conditions. Only the thread doing a wait may run its callback.
struct Interrupt
{
    pthread_t thread{};
    bool (*asked)(void *) = nullptr;
    void *context = nullptr;
    std::int64_t checked_ms = 0;
};
Interrupt g_interrupts[kSlots];

Template *g_templates[kSlots];
Connection *g_connections[kSlots];
Request *g_requests[kSlots];
bool g_started = false;

struct Guard
{
    Guard()
    {
        pthread_mutex_lock(&g_lock);
    }
    ~Guard()
    {
        pthread_mutex_unlock(&g_lock);
    }
};

template <typename T> int put(T **table, int base, T *item)
{
    Guard guard;
    for (int i = 0; i < kSlots; ++i)
    {
        if (table[i] == nullptr)
        {
            table[i] = item;
            return base + i;
        }
    }
    return -1;
}

template <typename T> T *get(T **table, int base, int id)
{
    Guard guard;
    return id >= base && id < base + kSlots ? table[id - base] : nullptr;
}

template <typename T> T *take(T **table, int base, int id)
{
    Guard guard;
    if (id < base || id >= base + kSlots)
        return nullptr;
    T *item = table[id - base];
    table[id - base] = nullptr;
    return item;
}

// The settings of whatever the id names.
Settings *settings_of(int id)
{
    if (Request *request = get(g_requests, kRequestBase, id))
        return &request->settings;
    if (Connection *connection = get(g_connections, kConnectionBase, id))
        return &connection->settings;
    if (Template *model = get(g_templates, kTemplateBase, id))
        return &model->settings;
    return nullptr;
}

std::int64_t now_ms()
{
    timespec now{};
    clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<std::int64_t>(now.tv_sec) * 1000 + now.tv_nsec / 1000000;
}

void say(const char *line)
{
    std::fputs(line, stdout);
    sceKernelDebugOutText(0, line);
}

std::size_t on_header(char *data, std::size_t size, std::size_t count, void *user)
{
    Request *request = static_cast<Request *>(user);
    const std::size_t total = size * count;
    // A sibling stream may drive curl after we returned the final headers.
    // Ignore trailers so the caller's view of that response remains valid.
    if (request->headers_done)
        return total;
    // A status line opens a new response: what a redirect said is dropped.
    if (total >= 5 && (std::memcmp(data, "HTTP/", 5) == 0 || std::memcmp(data, "ICY ", 4) == 0))
        request->response_headers.clear();
    request->response_headers.append(data, total);
    if (total <= 2) // the empty line that ends a response's headers
    {
        long status = 0;
        curl_easy_getinfo(request->easy, CURLINFO_RESPONSE_CODE, &status);
        const bool passing = status < 200 || (request->settings.redirect && status >= 300 &&
                                              status < 400 && status != 304);
        if (!passing)
        {
            request->status = status;
            request->headers_done = true;
        }
    }
    return total;
}

std::size_t on_body(char *data, std::size_t size, std::size_t count, void *user)
{
    Request *request = static_cast<Request *>(user);
    const auto available = request->body.size() - request->taken;
    if (available + size * count > request->high_water)
    {
        request->paused = true;
        return CURL_WRITEFUNC_PAUSE;
    }
    request->headers_done = true;
    request->body.append(data, size * count);
    return size * count;
}

// The controls belong to the player thread. A callback can itself stop a
// request, so invoke it outside both the table lock and the session lock.
bool interrupted()
{
    Interrupt callback;
    {
        Guard guard;
        for (auto &slot : g_interrupts)
        {
            if (!slot.asked || !pthread_equal(pthread_self(), slot.thread))
                continue;
            const auto now = now_ms();
            if (now - slot.checked_ms < 10)
                return false;
            slot.checked_ms = now;
            callback = slot;
            break;
        }
    }
    return callback.asked && callback.asked(callback.context);
}

// Any reader can advance all the streams. Route every completion to its
// owner, including a transfer which finished before its reader asked for it.
bool perform(CURLM *multi)
{
    int running = 0;
    if (curl_multi_perform(multi, &running) != CURLM_OK)
        return false;
    int queued = 0;
    while (CURLMsg *message = curl_multi_info_read(multi, &queued))
    {
        Request *owner = nullptr;
        if (message->msg != CURLMSG_DONE ||
            curl_easy_getinfo(message->easy_handle, CURLINFO_PRIVATE, &owner) != CURLE_OK || !owner)
            continue;
        owner->done = true;
        owner->result = message->data.result;
        if (owner->status == 0)
            curl_easy_getinfo(owner->easy, CURLINFO_RESPONSE_CODE, &owner->status);
    }
    return true;
}

// Snapshot curl's descriptors before unlocking. A slow channel must not hold
// up another reader or prevent it from adding/removing a stream. The wait is
// only a hint: curl checks the current sockets again on the next pass.
bool drive(Request *request, std::unique_lock<std::mutex> &lock)
{
    CURLM *multi = request->session->multi;
    const auto before = request->body.size();
    const bool had_headers = request->headers_done;
    if (!perform(multi))
    {
        request->result = CURLE_RECV_ERROR;
        request->done = true;
    }
    if (request->done || request->body.size() != before || request->headers_done != had_headers)
        return true;

    curl_waitfd sockets[2 * kSlots];
    pollfd descriptors[2 * kSlots];
    unsigned count = 0;
    if (curl_multi_waitfds(multi, sockets, 2 * kSlots, &count) != CURLM_OK)
        count = 0;
    for (unsigned i = 0; i < count; ++i)
    {
        const auto &socket = sockets[i];
        short events = 0;
        if (socket.events & CURL_WAIT_POLLIN)
            events |= POLLIN;
        if (socket.events & CURL_WAIT_POLLOUT)
            events |= POLLOUT;
        if (socket.events & CURL_WAIT_POLLPRI)
            events |= POLLPRI;
        descriptors[i] = {socket.fd, events, 0};
    }
    long timeout = -1;
    curl_multi_timeout(multi, &timeout);
    lock.unlock();
    const bool stop = request->aborted.load() || interrupted();
    if (!stop)
        poll(descriptors, count, timeout >= 0 && timeout < 10 ? static_cast<int>(timeout) : 10);
    lock.lock();
    return !stop && !request->aborted.load();
}

// The console gives a socket a 64 KB receive buffer. A sender may have that
// much on its way and no more, so a server 60 ms away delivers about 1 MB/s
// whatever the line could carry: measured as 1.07 MB/s for a 25 Mbit/s film
// that the same network gave a PC at 18 MB/s and more, and the film stopped
// every few seconds. The buffer is asked for before the connection is made
// (the window's scale is agreed then), the largest size the console accepts.
std::atomic<int> g_receive_buffer{-1}; // what the first socket was given, for the log

int on_socket(void *, curl_socket_t socket, curlsocktype)
{
    (void)console_curl_nonblocking(socket); // as console_curl_setup() does
    int granted = 0;
    for (int bytes = 4 * 1024 * 1024; bytes >= 256 * 1024; bytes /= 2)
        if (setsockopt(socket, SOL_SOCKET, SO_RCVBUF, &bytes, sizeof(bytes)) == 0)
        {
            granted = bytes;
            break;
        }
    int expected = -1;
    if (g_receive_buffer.compare_exchange_strong(expected, granted))
    {
        char line[120];
        std::snprintf(line, sizeof(line), "[ProsperoTV][http] socket receive buffer: %d KB%s\n",
                      granted / 1024, granted ? "" : " (the console's default kept)");
        say(line);
    }
    return CURL_SOCKOPT_OK;
}

int failure(CURLcode code)
{
    return -(kErrorBase + static_cast<int>(code));
}

int enqueue(Request *request)
{
    const auto setup = curl_easy_setopt(request->easy, CURLOPT_HTTP_VERSION, request->version);
    if (setup != CURLE_OK)
        return failure(setup);
    if (curl_multi_add_handle(request->session->multi, request->easy) != CURLM_OK)
        return failure(CURLE_FAILED_INIT);
    return 0;
}

int receive_headers(Request *request, std::unique_lock<std::mutex> &lock)
{
    while (!request->headers_done && !request->done)
    {
        if (request->aborted.load())
            return failure(CURLE_ABORTED_BY_CALLBACK);
        if (now_ms() > request->deadline)
            return failure(CURLE_OPERATION_TIMEDOUT);
        if (!drive(request, lock))
            return failure(CURLE_ABORTED_BY_CALLBACK);
    }
    if (request->aborted.load())
        return failure(CURLE_ABORTED_BY_CALLBACK);
    if (request->result == CURLE_OK)
        return 0;
    // When both attempts fail, curl can report the first QUIC error
    // even though the TCP fallback failed certificate verification.
    long verify = 0;
    if (request->result == CURLE_COULDNT_CONNECT &&
        curl_easy_getinfo(request->easy, CURLINFO_SSL_VERIFYRESULT, &verify) == CURLE_OK &&
        verify > 1) // OpenSSL starts at 1 before it has checked the certificate.
        request->result = CURLE_PEER_FAILED_VERIFICATION;
    // Neither the URL nor libcurl's own text, which may name the host.
    char line[160];
    std::snprintf(line, sizeof(line), "[ProsperoTV][http] request failed: %d (%s)\n",
                  static_cast<int>(request->result), curl_easy_strerror(request->result));
    say(line);
    return failure(request->result);
}

long to_ms(std::uint32_t usec)
{
    return static_cast<long>(usec / 1000U);
}

} // namespace

extern "C"
{

int tv_http_tls_init(std::size_t)
{
    return 1;
}

int tv_http_tls_term(int)
{
    return 0;
}

int tv_http_init(int, int, std::size_t)
{
    Guard guard;
    if (!g_started)
    {
        const CURLcode code = curl_global_init(CURL_GLOBAL_DEFAULT);
        if (code != CURLE_OK)
            return failure(code);
        g_started = true;
    }
    return 1; // libcurl stays set up for the life of the process
}

int tv_http_term(int)
{
    return 0;
}

int tv_http_create_template(int, const char *user_agent, int, int)
{
    Template *model = new Template;
    CURLM *multi = model->session->multi;
    if (!multi)
    {
        delete model;
        return failure(CURLE_FAILED_INIT);
    }
    curl_multi_setopt(multi, CURLMOPT_PIPELINING, CURLPIPE_MULTIPLEX);
    curl_multi_setopt(multi, CURLMOPT_MAXCONNECTS, 8L);
    model->settings.user_agent = user_agent != nullptr ? user_agent : "";
    const int id = put(g_templates, kTemplateBase, model);
    if (id < 0)
        delete model;
    return id;
}

int tv_http_delete_template(int id)
{
    delete take(g_templates, kTemplateBase, id);
    return 0;
}

int tv_http_create_connection(int template_id, const char *, int)
{
    Template *model = get(g_templates, kTemplateBase, template_id);
    if (model == nullptr)
        return -1;
    Connection *connection = new Connection;
    connection->settings = model->settings;
    connection->session = model->session;
    const int id = put(g_connections, kConnectionBase, connection);
    if (id < 0)
        delete connection;
    return id;
}

int tv_http_delete_connection(int id)
{
    Connection *connection = take(g_connections, kConnectionBase, id);
    if (connection == nullptr)
        return -1;
    delete connection;
    return 0;
}

int tv_http_create_request(int connection_id, int, const char *url, std::uint64_t)
{
    Connection *connection = get(g_connections, kConnectionBase, connection_id);
    if (connection == nullptr || url == nullptr)
        return -1;
    Request *request = new Request;
    request->settings = connection->settings;
    request->session = connection->session;
    request->url = url;
    request->origin = iptv::http::RequestOrigin(url);
    const int id = put(g_requests, kRequestBase, request);
    if (id < 0)
        delete request;
    return id;
}

int tv_http_delete_request(int id)
{
    // Out of the table first: an abort from another thread no longer finds it.
    Request *request = take(g_requests, kRequestBase, id);
    if (request == nullptr)
        return -1;
    if (request->easy != nullptr)
    {
        const std::lock_guard lock(request->session->lock);
        curl_multi_remove_handle(request->session->multi, request->easy);
        curl_easy_cleanup(request->easy);
    }
    curl_slist_free_all(request->header_list);
    delete request;
    return 0;
}

int tv_http_add_header(int id, const char *name, const char *value, std::uint32_t)
{
    Request *request = get(g_requests, kRequestBase, id);
    if (request == nullptr || name == nullptr || value == nullptr || request->sent)
        return -1;
    for (auto &header : request->headers)
    {
        if (strcasecmp(header.first.c_str(), name) == 0)
        {
            header.second = value;
            return 0;
        }
    }
    request->headers.emplace_back(name, value);
    return 0;
}

int tv_http_set_redirect(int id, int enabled)
{
    Settings *settings = settings_of(id);
    if (settings == nullptr)
        return -1;
    settings->redirect = enabled != 0;
    return 0;
}

int tv_http_set_resolve_timeout(int id, std::uint32_t usec)
{
    Settings *settings = settings_of(id);
    if (settings == nullptr)
        return -1;
    settings->resolve_ms = to_ms(usec);
    return 0;
}

int tv_http_set_connect_timeout(int id, std::uint32_t usec)
{
    Settings *settings = settings_of(id);
    if (settings == nullptr)
        return -1;
    settings->connect_ms = to_ms(usec);
    return 0;
}

int tv_http_set_send_timeout(int id, std::uint32_t)
{
    return settings_of(id) != nullptr ? 0 : -1; // a GET has nothing to send after its headers
}

int tv_http_set_receive_timeout(int id, std::uint32_t usec)
{
    Settings *settings = settings_of(id);
    if (settings == nullptr)
        return -1;
    settings->receive_ms = to_ms(usec);
    return 0;
}

int tv_http_set_block_size(int id, std::uint32_t)
{
    return settings_of(id) != nullptr ? 0 : -1;
}

int tv_http_multiplexed(int id)
{
    Request *request = get(g_requests, kRequestBase, id);
    if (!request || !request->sent)
        return 0;
    const std::lock_guard lock(request->session->lock);
    long version = 0;
    curl_easy_getinfo(request->easy, CURLINFO_HTTP_VERSION, &version);
    return version == CURL_HTTP_VERSION_2_0 || version == CURL_HTTP_VERSION_3;
}

static int prepare(Request *request)
{
    request->easy = curl_easy_init();
    if (request->easy == nullptr)
        return failure(CURLE_FAILED_INIT);
    CURL *easy = request->easy;
    // No signals, the console's list of authorities, non-blocking sockets.
    console_curl_setup(easy);
    curl_easy_setopt(easy, CURLOPT_SOCKOPTFUNCTION, on_socket);
    curl_easy_setopt(easy, CURLOPT_PRIVATE, request);
    curl_easy_setopt(easy, CURLOPT_PIPEWAIT, 1L);
    for (const auto &header : request->headers)
    {
        auto *list =
            curl_slist_append(request->header_list, (header.first + ": " + header.second).c_str());
        if (!list)
            return failure(CURLE_OUT_OF_MEMORY);
        request->header_list = list;
    }
    // The name lookup counts toward libcurl's connection limit.
    const long connect_ms = request->settings.resolve_ms + request->settings.connect_ms;
    curl_easy_setopt(easy, CURLOPT_URL, request->url.c_str());
    curl_easy_setopt(easy, CURLOPT_USERAGENT, request->settings.user_agent.c_str());
    curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, request->settings.redirect ? 1L : 0L);
    curl_easy_setopt(easy, CURLOPT_MAXREDIRS, 8L);
    curl_easy_setopt(easy, CURLOPT_BUFFERSIZE, 256L * 1024L);
    curl_easy_setopt(easy, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(easy, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT_MS, connect_ms);
    curl_easy_setopt(easy, CURLOPT_HTTPHEADER, request->header_list);
    curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, on_header);
    curl_easy_setopt(easy, CURLOPT_HEADERDATA, request);
    curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(easy, CURLOPT_WRITEDATA, request);

    const auto start = now_ms();
    request->deadline = start + connect_ms + request->settings.receive_ms;
    request->version = request->session->versions.choose(
        request->origin, curl_version_info(CURLVERSION_NOW)->features, start);
    return enqueue(request);
}

int tv_http_queue(int id)
{
    Request *request = get(g_requests, kRequestBase, id);
    if (!request || request->easy)
        return -1;
    const std::lock_guard lock(request->session->lock);
    // Limit lookahead to the start of the next segment. The active reader
    // drives both transfers, so no download thread or extra poll loop.
    request->high_water = 256 * 1024;
    const int result = prepare(request);
    if (!result && !perform(request->session->multi))
        return failure(CURLE_RECV_ERROR);
    return result;
}

int tv_http_send(int id, const void *, std::size_t)
{
    Request *request = get(g_requests, kRequestBase, id);
    if (!request || request->sent)
        return -1;
    request->sent = true;
    std::unique_lock lock(request->session->lock);
    if (!request->easy)
    {
        const int result = prepare(request);
        if (result < 0)
            return result;
    }
    request->high_water = kHighWater;
    CURL *easy = request->easy;
    auto &version = request->version;
    const auto &origin = request->origin;
    int result = receive_headers(request, lock);
    long actual = 0;
    curl_easy_getinfo(easy, CURLINFO_HTTP_VERSION, &actual);
    // Try negotiation again if a remembered transport no longer connects.
    // A 1.0 response to a 1.1 GET already works. Only send a second GET
    // when the server explicitly rejects the version.
    const long preferred =
        tv::http::preferred(origin, curl_version_info(CURLVERSION_NOW)->features);
    const bool stale = result == failure(CURLE_COULDNT_CONNECT) && version != preferred;
    const bool rejected = !result && request->status == 505 && version != CURL_HTTP_VERSION_1_0;
    if ((stale || rejected) && !request->settings.redirect)
    {
        if (curl_multi_remove_handle(request->session->multi, easy) != CURLM_OK)
            return failure(CURLE_FAILED_INIT);
        curl_easy_setopt(easy, CURLOPT_FRESH_CONNECT, 1L);
        request->status = 0;
        request->result = CURLE_OK;
        request->response_headers.clear();
        request->body.clear();
        request->done = request->headers_done = request->paused = false;
        if (stale)
            version = preferred;
        else if (actual == CURL_HTTP_VERSION_3 || actual == CURL_HTTP_VERSION_2_0)
            version = CURL_HTTP_VERSION_1_1;
        else
            version = CURL_HTTP_VERSION_1_0;
        result = enqueue(request);
        if (!result)
            result = receive_headers(request, lock);
        curl_easy_getinfo(easy, CURLINFO_HTTP_VERSION, &actual);
    }
    if (!result && request->status >= 200 && request->status < 300 && !request->settings.redirect)
    {
        // Some legacy servers accept only a 1.0 request but reply with 1.1.
        request->session->versions.remember(
            origin, version == CURL_HTTP_VERSION_1_0 ? version : actual, now_ms());
    }
    return result;
}

int tv_http_status(int id, int *status)
{
    Request *request = get(g_requests, kRequestBase, id);
    if (request == nullptr || status == nullptr || !request->sent)
        return -1;
    const std::lock_guard lock(request->session->lock);
    *status = static_cast<int>(request->status);
    return 0;
}

int tv_http_headers(int id, char **headers, std::size_t *size)
{
    Request *request = get(g_requests, kRequestBase, id);
    if (request == nullptr || headers == nullptr || size == nullptr || !request->sent)
        return -1;
    const std::lock_guard lock(request->session->lock);
    *headers = request->response_headers.data();
    *size = request->response_headers.size();
    return 0;
}

int tv_http_read(int id, void *data, std::size_t size)
{
    Request *request = get(g_requests, kRequestBase, id);
    if (request == nullptr || data == nullptr || !request->sent)
        return -1;
    if (size == 0)
        return 0;
    std::unique_lock lock(request->session->lock);
    std::int64_t quiet_since = now_ms();
    for (;;)
    {
        if (request->aborted.load())
            return failure(CURLE_ABORTED_BY_CALLBACK);
        const std::size_t available = request->body.size() - request->taken;
        if (available != 0)
        {
            const std::size_t count = available < size ? available : size;
            std::memcpy(data, request->body.data() + request->taken, count);
            request->taken += count;
            if (request->taken == request->body.size())
            {
                request->body.clear();
                request->taken = 0;
            }
            else if (request->taken >= 1024u * 1024u)
            {
                request->body.erase(0, request->taken);
                request->taken = 0;
            }
            if (request->paused && request->body.size() - request->taken < request->high_water / 2)
            {
                request->paused = false;
                curl_easy_pause(request->easy, CURLPAUSE_CONT);
            }
            return static_cast<int>(count);
        }
        if (request->done)
            return request->result == CURLE_OK ? 0 : failure(request->result);
        if (now_ms() - quiet_since > request->settings.receive_ms)
            return failure(CURLE_OPERATION_TIMEDOUT);
        if (!drive(request, lock))
            return failure(CURLE_ABORTED_BY_CALLBACK);
    }
}

// The calling thread's network waits ask `asked` whether to stop (nullptr: no longer).
void tv_http_set_interrupt(bool (*asked)(void *), void *context)
{
    Guard guard;
    const auto self = pthread_self();
    Interrupt *available = nullptr;
    for (auto &slot : g_interrupts)
    {
        if (slot.asked && pthread_equal(self, slot.thread))
        {
            slot = {self, asked, context, 0};
            return;
        }
        if (!slot.asked && !available)
            available = &slot;
    }
    if (available && asked)
        *available = {self, asked, context, 0};
}

int tv_http_abort(int id)
{
    // The owner checks this within the bounded poll interval.
    Guard guard;
    if (id < kRequestBase || id >= kRequestBase + kSlots ||
        g_requests[id - kRequestBase] == nullptr)
        return -1;
    Request *request = g_requests[id - kRequestBase];
    request->aborted.store(true);
    return 0;
}

} // extern "C"
