// ProsperoTV - The live preview's small web server: one page, one WebSocket a viewer.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <atomic>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace live
{

// A picture of the interface, ready to send.
struct Picture
{
    std::uint64_t number = 0;
    std::string jpeg;
    // The last message of each viewer that this picture already shows.
    std::vector<std::pair<unsigned, std::uint32_t>> seen;
};

// What a viewer did. The text is one message of the page (see page/page.js).
struct Event
{
    enum class Kind
    {
        joined,
        message,
        left
    } kind = Kind::message;
    unsigned viewer = 0;
    std::string text;
};

struct ServerOptions
{
    std::string address = "127.0.0.1";
    int port = 8780;
    std::string page_dir;
    // Names besides localhost, 127.0.0.1 and [::1] that the page may be opened by.
    std::vector<std::string> hosts;
};

// Whether the server answers a request for this Host. A page of another site can reach
// localhost through a name of its own (DNS rebinding); the name gives it away.
bool host_allowed(std::string_view host, const std::vector<std::string> &extra);
// Whether an Origin is the page this server gave out: http(s)://<the request's Host>.
bool origin_allowed(std::string_view origin, std::string_view host);

// One thread serves every connection. Pictures are not queued: a slow viewer misses the ones in
// between, and always gets the newest.
class Server
{
  public:
    Server();
    Server(const Server &) = delete;
    Server &operator=(const Server &) = delete;
    ~Server();

    // Listens and starts the thread. port_in_use tells that failure from the others.
    bool start(const ServerOptions &options, std::string *error, bool *port_in_use);
    void stop();

    std::vector<Event> take_events();
    void show(std::shared_ptr<const Picture> picture);
    // A JSON message for every viewer; those who join later get it too, until the next one.
    void announce(std::string json);
    unsigned viewers() const
    {
        return viewers_.load();
    }

  private:
    struct Connection;
    void run();
    void wake();
    void accept_one();
    void receive(Connection &connection);
    void answer(Connection &connection);
    void read_messages(Connection &connection);
    void fill(Connection &connection);
    void flush(Connection &connection);

    ServerOptions options_;
    int listener_ = -1;
    int wake_[2] = {-1, -1};
    std::thread thread_;
    std::atomic<bool> stopping_{false};
    std::atomic<unsigned> viewers_{0};
    std::vector<std::unique_ptr<Connection>> connections_;
    unsigned next_viewer_ = 1;

    std::mutex mutex_; // the members below
    std::vector<Event> events_;
    std::shared_ptr<const Picture> picture_;
    std::string announcement_;
    std::uint64_t announcement_number_ = 0;
};

} // namespace live
