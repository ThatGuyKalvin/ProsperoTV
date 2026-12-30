// ProsperoTV - A stream provider on this PC, with faults, for the player tests.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace player_test
{

using Bytes = std::shared_ptr<const std::string>;

struct Request
{
    std::string path;          // with its query
    std::int64_t offset = -1;  // where a Range request starts, or -1
    std::int64_t end = -1;     // the last byte it asks for, or -1
    unsigned count = 0;        // of this path, from 1
    std::uint64_t at_us = 0;   // console clock
    std::string authorization; // as sent
    std::string version;       // HTTP version on the request line
};

// What to answer. Positions (drop_at, stall_at) are in the whole body, not in the reply.
struct Reply
{
    int status = 200;
    std::string location;
    Bytes body;
    bool ranges = true;          // honours a Range request
    bool sized = true;           // names a Content-Length; live streams do not
    std::int64_t drop_at = -1;   // the connection breaks before this byte
    std::int64_t stall_at = -1;  // nothing more is sent from this byte on, but it stays open
    bool silent = false;         // accepts the request and never answers
    double bytes_per_second = 0; // of the console's clock; 0 is as fast as it goes
    std::int64_t burst = 0;      // sent at once before that rate applies
    bool chunked = false;        // HTTP transfer chunks independent of media boundaries
    std::shared_ptr<std::atomic<bool>> release{}; // resume at stall_at when true
};

using Handler = std::function<Reply(const Request &)>;

// Listens on 127.0.0.1 only.
class StreamServer
{
  public:
    StreamServer();
    ~StreamServer();
    StreamServer(const StreamServer &) = delete;
    StreamServer &operator=(const StreamServer &) = delete;

    // http://127.0.0.1:<port>
    std::string origin() const;
    std::string url(const std::string &path) const
    {
        return origin() + path;
    }
    void on(const std::string &path, Handler handler);
    void on(const std::string &path, Reply reply)
    {
        on(path, [reply](const Request &) { return reply; });
    }
    // New connections are refused, and every open one breaks, until Accept().
    void Refuse();
    void Accept();
    // Breaks every open connection; new ones are welcome.
    void DropConnections();
    std::vector<Request> Requests(const std::string &path = {}) const;

  private:
    struct Client;
    void Bind();
    void Serve();
    void Answer(Client &client);
    bool Send(Client &client, const char *data, std::size_t bytes);
    void Hold(Client &client);

    int listener_ = -1;
    bool listening_ = false;
    std::uint16_t port_ = 0;
    std::atomic<bool> stopping_{false};
    std::thread thread_;
    mutable std::mutex mutex_;
    std::map<std::string, Handler> handlers_;
    std::vector<Request> requests_;
    std::vector<std::unique_ptr<Client>> clients_;
};

Bytes ReadFile(const std::string &path);

} // namespace player_test
