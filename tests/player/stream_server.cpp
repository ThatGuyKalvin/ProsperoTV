// ProsperoTV - A stream provider on this PC, with faults, for the player tests.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "stream_server.h"

#include "console.h"

#include <algorithm>
#include <arpa/inet.h>
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <stdexcept>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

namespace player_test
{

struct StreamServer::Client
{
    int socket = -1;
    std::atomic<bool> broken{false}, done{false};
    std::thread thread;
};

namespace
{

constexpr int kPollMilliseconds = 2;

const char *Reason(int status)
{
    switch (status)
    {
    case 200:
        return "OK";
    case 206:
        return "Partial Content";
    case 302:
        return "Found";
    case 403:
        return "Forbidden";
    case 404:
        return "Not Found";
    case 416:
        return "Range Not Satisfiable";
    default:
        return "Error";
    }
}

std::string Header(const std::string &head, const char *name)
{
    const std::size_t length = std::strlen(name);
    for (auto at = head.find("\r\n"); at != std::string::npos; at = head.find("\r\n", at + 2))
    {
        const char *line = head.c_str() + at + 2;
        if (strncasecmp(line, name, length) == 0 && line[length] == ':')
        {
            const char *value = line + length + 1;
            while (*value == ' ')
                ++value;
            return std::string(value, std::strcspn(value, "\r\n"));
        }
    }
    return {};
}

} // namespace

StreamServer::StreamServer()
{
    Bind();
    Accept();
    thread_ = std::thread([this] { Serve(); });
}

StreamServer::~StreamServer()
{
    stopping_ = true;
    thread_.join();
    for (auto &client : clients_)
    {
        client->thread.join();
        close(client->socket);
    }
    close(listener_);
}

std::string StreamServer::origin() const
{
    return "http://127.0.0.1:" + std::to_string(port_);
}

void StreamServer::on(const std::string &path, Handler handler)
{
    const std::lock_guard lock(mutex_);
    handlers_[path] = std::move(handler);
}

// A bound socket that does not listen refuses connections and keeps the port from others.
void StreamServer::Bind()
{
    listener_ = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    const int yes = 1;
    setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    address.sin_port = htons(port_);
    socklen_t size = sizeof(address);
    if (listener_ < 0 || bind(listener_, reinterpret_cast<sockaddr *>(&address), size) != 0 ||
        getsockname(listener_, reinterpret_cast<sockaddr *>(&address), &size) != 0)
        throw std::runtime_error(std::string("test server: ") + std::strerror(errno));
    port_ = ntohs(address.sin_port);
}

void StreamServer::Refuse()
{
    const std::lock_guard lock(mutex_);
    close(listener_);
    listening_ = false;
    Bind();
    for (auto &client : clients_)
        client->broken = true;
}

void StreamServer::Accept()
{
    const std::lock_guard lock(mutex_);
    if (!listening_ && listen(listener_, 32) != 0)
        throw std::runtime_error(std::string("test server: ") + std::strerror(errno));
    listening_ = true;
}

void StreamServer::DropConnections()
{
    const std::lock_guard lock(mutex_);
    for (auto &client : clients_)
        client->broken = true;
}

std::vector<Request> StreamServer::Requests(const std::string &path) const
{
    const std::lock_guard lock(mutex_);
    std::vector<Request> found;
    std::copy_if(requests_.begin(), requests_.end(), std::back_inserter(found),
                 [&](const auto &request) { return path.empty() || request.path == path; });
    return found;
}

void StreamServer::Serve()
{
    while (!stopping_)
    {
        {
            const std::lock_guard lock(mutex_);
            const int accepted =
                listening_ ? accept4(listener_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC)
                           : -1;
            if (accepted >= 0)
            {
                const int yes = 1;
                setsockopt(accepted, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof(yes));
                clients_.push_back(std::make_unique<Client>());
                auto &client = *clients_.back();
                client.socket = accepted;
                client.thread = std::thread(
                    [this, &client]
                    {
                        Answer(client);
                        // A connection that was broken on purpose ends in a reset, not politely.
                        const linger reset{1, 0};
                        if (client.broken)
                            setsockopt(client.socket, SOL_SOCKET, SO_LINGER, &reset, sizeof(reset));
                        client.done = true;
                    });
                continue;
            }
            for (auto at = clients_.begin(); at != clients_.end();)
            {
                if (!(*at)->done)
                {
                    ++at;
                    continue;
                }
                (*at)->thread.join();
                close((*at)->socket);
                at = clients_.erase(at);
            }
        }
        poll(nullptr, 0, kPollMilliseconds);
    }
}

// False once the connection is over, from either side.
bool StreamServer::Send(Client &client, const char *data, std::size_t bytes)
{
    while (bytes)
    {
        if (stopping_ || client.broken)
            return false;
        const auto sent = send(client.socket, data, bytes, MSG_NOSIGNAL);
        if (sent > 0)
        {
            data += sent;
            bytes -= static_cast<std::size_t>(sent);
            continue;
        }
        if (sent < 0 && errno != EAGAIN && errno != EINTR)
            return false;
        pollfd wait{client.socket, POLLOUT, 0};
        poll(&wait, 1, kPollMilliseconds);
    }
    return true;
}

// Keeps the connection open without a word until somebody ends it.
void StreamServer::Hold(Client &client)
{
    while (!stopping_ && !client.broken)
    {
        char byte = 0;
        const auto got = recv(client.socket, &byte, 1, MSG_DONTWAIT);
        if (got == 0 || (got < 0 && errno != EAGAIN && errno != EINTR))
            return;
        poll(nullptr, 0, kPollMilliseconds);
    }
}

void StreamServer::Answer(Client &client)
{
    std::string head;
    while (head.find("\r\n\r\n") == std::string::npos)
    {
        if (stopping_ || client.broken)
            return;
        char buffer[4096];
        const auto got = recv(client.socket, buffer, sizeof(buffer), 0);
        if (got == 0 || (got < 0 && errno != EAGAIN && errno != EINTR))
            return;
        if (got > 0)
        {
            head.append(buffer, static_cast<std::size_t>(got));
            continue;
        }
        pollfd wait{client.socket, POLLIN, 0};
        poll(&wait, 1, kPollMilliseconds);
    }
    Request request;
    const auto first = head.find(' ');
    request.path = head.substr(first + 1, head.find(' ', first + 1) - first - 1);
    const auto version = first + request.path.size() + 2;
    request.version = head.substr(version, head.find('\r') - version);
    request.at_us = console::Now();
    request.authorization = Header(head, "Authorization");
    if (const auto range = Header(head, "Range"); range.starts_with("bytes="))
    {
        char *rest = nullptr;
        request.offset = std::strtoll(range.c_str() + 6, &rest, 10);
        if (*rest == '-' && rest[1])
            request.end = std::strtoll(rest + 1, nullptr, 10);
    }
    Handler handler;
    {
        const std::lock_guard lock(mutex_);
        request.count = 1 + static_cast<unsigned>(std::count_if(
                                requests_.begin(), requests_.end(),
                                [&](const auto &other) { return other.path == request.path; }));
        requests_.push_back(request);
        if (const auto found = handlers_.find(request.path); found != handlers_.end())
            handler = found->second;
    }
    Reply reply;
    if (handler)
        reply = handler(request);
    else
        reply.status = 404;
    if (reply.silent)
        return Hold(client);

    static const Bytes kNothing = std::make_shared<const std::string>();
    const std::string &body = reply.body ? *reply.body : *kNothing;
    const auto size = static_cast<std::int64_t>(body.size());
    std::int64_t begin = 0, end = size;
    std::string range;
    if (reply.status == 200 && reply.ranges && request.offset >= 0)
    {
        if (request.offset >= size)
        {
            reply.status = 416;
            begin = end;
        }
        else
        {
            reply.status = 206;
            begin = request.offset;
            if (request.end >= 0)
                end = std::min(size, request.end + 1);
            range = "Content-Range: bytes " + std::to_string(begin) + "-" +
                    std::to_string(end - 1) + "/" + std::to_string(size) + "\r\n";
        }
    }
    std::string answer = "HTTP/1.1 " + std::to_string(reply.status) + " " + Reason(reply.status) +
                         "\r\nConnection: close\r\n" + range;
    if (!reply.location.empty())
        answer += "Location: " + reply.location + "\r\n";
    if (reply.chunked)
        answer += "Transfer-Encoding: chunked\r\n";
    else if (reply.sized)
        answer += "Content-Length: " + std::to_string(end - begin) + "\r\n";
    if (!Send(client, (answer + "\r\n").data(), answer.size() + 2u))
        return;

    auto stop = end;
    if (reply.drop_at >= 0)
        stop = std::min(stop, std::max(begin, reply.drop_at));
    if (reply.stall_at >= 0)
        stop = std::min(stop, std::max(begin, reply.stall_at));
    const auto started = console::Now();
    for (auto at = begin; at < end;)
    {
        if (at == stop)
        {
            if (!reply.release || stop != reply.stall_at)
                break;
            while (!reply.release->load())
            {
                if (stopping_ || client.broken)
                    return;
                poll(nullptr, 0, kPollMilliseconds);
            }
            stop = reply.drop_at > at ? std::min(end, reply.drop_at) : end;
        }
        auto allowed = stop - at;
        if (reply.bytes_per_second > 0)
        {
            const auto due = reply.burst + static_cast<std::int64_t>(
                                               static_cast<double>(console::Now() - started) /
                                               1000000.0 * reply.bytes_per_second);
            allowed = std::min(allowed, due - (at - begin));
            if (allowed <= 0)
            {
                if (stopping_ || client.broken)
                    return;
                poll(nullptr, 0, kPollMilliseconds);
                continue;
            }
        }
        const auto chunk = std::min<std::int64_t>(allowed, reply.chunked ? 4093 : 64 * 1024);
        if (reply.chunked)
        {
            char count[16];
            const auto last = std::to_chars(count, count + sizeof(count), chunk, 16);
            if (!Send(client, count, last.ptr - count) || !Send(client, "\r\n", 2))
                return;
        }
        if (!Send(client, body.data() + at, static_cast<std::size_t>(chunk)))
            return;
        if (reply.chunked && !Send(client, "\r\n", 2))
            return;
        at += chunk;
    }
    if (reply.chunked && stop == end && !Send(client, "0\r\n\r\n", 5))
        return;
    if (stop < end && reply.stall_at >= 0 && stop == std::max(begin, reply.stall_at))
        return Hold(client);
    // The end, or a break: the socket closes when this returns. What was sent still arrives.
    shutdown(client.socket, SHUT_WR);
    if (stop == end)
        Hold(client);
}

Bytes ReadFile(const std::string &path)
{
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error("cannot read " + path);
    return std::make_shared<const std::string>(std::istreambuf_iterator<char>(file),
                                               std::istreambuf_iterator<char>());
}

} // namespace player_test
