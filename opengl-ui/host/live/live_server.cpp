// ProsperoTV - The live preview's small web server: one page, one WebSocket a viewer.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "live_server.hpp"

#include <openssl/evp.h>

#include <algorithm>
#include <arpa/inet.h>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <fstream>
#include <iterator>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

namespace live
{

namespace
{

constexpr std::size_t kMaxRequest = 8192;
// The longest message is the text of the on-screen keyboard: 255 characters.
constexpr std::size_t kMaxMessage = 4096;
constexpr std::size_t kMaxConnections = 32;
// Pictures sent to a viewer and not drawn there yet: one on its way, one being drawn.
constexpr unsigned kMaxUndrawn = 2;
constexpr std::size_t kMaxQueued = 8u << 20;
constexpr std::int64_t kRequestSeconds = 10;

std::int64_t now_seconds()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

std::string lower(std::string_view text)
{
    std::string result(text);
    for (char &c : result)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return result;
}

std::string_view trim(std::string_view text)
{
    while (!text.empty() && (text.front() == ' ' || text.front() == '\t'))
        text.remove_prefix(1);
    while (!text.empty() && (text.back() == ' ' || text.back() == '\t'))
        text.remove_suffix(1);
    return text;
}

// RFC 6455, 4.2.2: base64(SHA-1(key + a fixed text)).
std::string accept_key(std::string_view key)
{
    const std::string input = std::string(key) + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned size = 0;
    if (EVP_Digest(input.data(), input.size(), digest, &size, EVP_sha1(), nullptr) != 1)
        return {};
    unsigned char text[2 * EVP_MAX_MD_SIZE];
    const int length = EVP_EncodeBlock(text, digest, static_cast<int>(size));
    return std::string(reinterpret_cast<const char *>(text), static_cast<std::size_t>(length));
}

void append_frame(std::string &out, unsigned opcode, std::string_view head, std::string_view body)
{
    const std::uint64_t size = head.size() + body.size();
    out += static_cast<char>(0x80u | opcode);
    if (size < 126)
        out += static_cast<char>(size);
    else
    {
        const int bytes = size < 65536 ? 2 : 8;
        out += static_cast<char>(bytes == 2 ? 126 : 127);
        for (int i = bytes - 1; i >= 0; --i)
            out += static_cast<char>((size >> (8 * i)) & 0xff);
    }
    out += head;
    out += body;
}

// The fields of a request that matter here; a repeated Host, Origin or key makes it invalid.
struct Request
{
    std::string method, path, host, origin, key, upgrade, version;
    bool valid = false, has_origin = false;
};

Request parse_request(std::string_view text)
{
    Request request;
    std::size_t end = text.find("\r\n");
    const std::string_view line = text.substr(0, end);
    const std::size_t first = line.find(' ');
    const std::size_t second = line.find(' ', first == std::string_view::npos ? first : first + 1);
    if (second == std::string_view::npos || line.substr(second + 1) != "HTTP/1.1")
        return request;
    request.method = line.substr(0, first);
    request.path = line.substr(first + 1, second - first - 1);
    bool has_host = false, has_key = false;
    while (end != std::string_view::npos)
    {
        const std::size_t begin = end + 2;
        end = text.find("\r\n", begin);
        const std::string_view field =
            text.substr(begin, end == std::string_view::npos ? end : end - begin);
        if (field.empty())
            break;
        const std::size_t colon = field.find(':');
        if (colon == std::string_view::npos)
            return request;
        const std::string name = lower(field.substr(0, colon));
        const std::string_view value = trim(field.substr(colon + 1));
        const auto once = [&](bool &seen, std::string &into)
        {
            const bool repeated = seen;
            seen = true;
            into = value;
            return !repeated;
        };
        if ((name == "host" && !once(has_host, request.host)) ||
            (name == "origin" && !once(request.has_origin, request.origin)) ||
            (name == "sec-websocket-key" && !once(has_key, request.key)))
            return request;
        if (name == "upgrade")
            request.upgrade = lower(value);
        if (name == "sec-websocket-version")
            request.version = value;
        // Nothing here takes a body.
        if (name == "transfer-encoding" || (name == "content-length" && value != "0"))
            return request;
    }
    request.valid = has_host;
    return request;
}

std::string response(const char *status, const char *type, std::string_view body)
{
    std::string out = "HTTP/1.1 ";
    out += status;
    out += "\r\nContent-Type: ";
    out += type;
    out += "\r\nContent-Length: " + std::to_string(body.size());
    out += "\r\nConnection: close\r\nCache-Control: no-store\r\n"
           "X-Content-Type-Options: nosniff\r\nX-Frame-Options: DENY\r\n"
           "Referrer-Policy: no-referrer\r\nCross-Origin-Resource-Policy: same-origin\r\n"
           "Content-Security-Policy: default-src 'none'; script-src 'self'; style-src 'self'; "
           "connect-src 'self' ws: wss:; frame-ancestors 'none'; base-uri 'none'; "
           "form-action 'none'\r\n\r\n";
    out += body;
    return out;
}

} // namespace

bool host_allowed(std::string_view host, const std::vector<std::string> &extra)
{
    std::string name = lower(host);
    const std::size_t bracket = name.find(']');
    const std::size_t colon = name.find(':', bracket == std::string::npos ? 0 : bracket);
    if (colon != std::string::npos)
    {
        // A container may publish the port under another number.
        const std::string_view port = std::string_view(name).substr(colon + 1);
        if (port.empty() || port.size() > 5 ||
            port.find_first_not_of("0123456789") != std::string_view::npos)
            return false;
        name.resize(colon);
    }
    return name == "localhost" || name == "127.0.0.1" || name == "[::1]" ||
           std::any_of(extra.begin(), extra.end(),
                       [&](const std::string &other) { return lower(other) == name; });
}

bool origin_allowed(std::string_view origin, std::string_view host)
{
    const std::string own = lower(host), from = lower(origin);
    return !own.empty() && (from == "http://" + own || from == "https://" + own);
}

struct Server::Connection
{
    int socket = -1;
    unsigned viewer = 0; // 0 until it is a WebSocket
    std::string in, out;
    std::size_t sent = 0;
    bool closing = false; // close once `out` is sent
    bool dead = false;
    unsigned undrawn = 0;
    std::uint64_t picture = 0, announcement = 0;
    std::int64_t deadline = 0;
};

Server::Server() = default;

Server::~Server()
{
    stop();
}

bool Server::start(const ServerOptions &options, std::string *error, bool *port_in_use)
{
    options_ = options;
    *port_in_use = false;
    const auto fail = [&](const std::string &what)
    {
        *error = what + ": " + std::strerror(errno);
        for (int *descriptor : {&listener_, &wake_[0], &wake_[1]})
            if (*descriptor >= 0)
            {
                close(*descriptor);
                *descriptor = -1;
            }
        return false;
    };
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(static_cast<std::uint16_t>(options.port));
    if (inet_pton(AF_INET, options.address.c_str(), &address.sin_addr) != 1)
    {
        errno = EINVAL;
        return fail(options.address + " is not an IPv4 address");
    }
    listener_ = socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
    if (listener_ < 0 || pipe2(wake_, O_NONBLOCK | O_CLOEXEC) != 0)
        return fail("socket");
    const int on = 1;
    (void)setsockopt(listener_, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    if (bind(listener_, reinterpret_cast<const sockaddr *>(&address), sizeof(address)) != 0 ||
        listen(listener_, 16) != 0)
    {
        *port_in_use = errno == EADDRINUSE;
        return fail(options.address + ":" + std::to_string(options.port));
    }
    stopping_.store(false);
    thread_ = std::thread([this] { run(); });
    return true;
}

void Server::stop()
{
    if (!thread_.joinable())
        return;
    stopping_.store(true);
    wake();
    thread_.join();
    for (int *descriptor : {&listener_, &wake_[0], &wake_[1]})
    {
        close(*descriptor);
        *descriptor = -1;
    }
}

void Server::wake()
{
    const char byte = 0;
    (void)!write(wake_[1], &byte, 1); // full: it is awake already
}

std::vector<Event> Server::take_events()
{
    const std::lock_guard lock(mutex_);
    return std::exchange(events_, {});
}

void Server::show(std::shared_ptr<const Picture> picture)
{
    {
        const std::lock_guard lock(mutex_);
        picture_ = std::move(picture);
    }
    wake();
}

void Server::announce(std::string json)
{
    {
        const std::lock_guard lock(mutex_);
        announcement_ = std::move(json);
        ++announcement_number_;
    }
    wake();
}

void Server::run()
{
    while (!stopping_.load())
    {
        std::vector<pollfd> waits;
        waits.push_back({wake_[0], POLLIN, 0});
        waits.push_back({listener_, POLLIN, 0});
        for (const auto &connection : connections_)
        {
            const bool writing = connection->sent < connection->out.size();
            // A viewer that does not take its answers is not read either.
            const short reading = connection->out.size() < kMaxQueued ? POLLIN : 0;
            waits.push_back(
                {connection->socket, static_cast<short>(reading | (writing ? POLLOUT : 0)), 0});
        }
        if (poll(waits.data(), waits.size(), 1000) < 0 && errno != EINTR)
            break;
        char drained[256];
        while (read(wake_[0], drained, sizeof(drained)) > 0)
        {
        }
        const std::size_t known = connections_.size();
        for (std::size_t i = 0; i < known; ++i)
        {
            Connection &connection = *connections_[i];
            if ((waits[i + 2].revents & (POLLIN | POLLHUP | POLLERR)) != 0)
                receive(connection);
            if (!connection.dead && connection.viewer != 0)
                fill(connection);
            if (!connection.dead)
                flush(connection);
            if (connection.viewer == 0 && now_seconds() > connection.deadline)
                connection.dead = true;
        }
        if ((waits[1].revents & POLLIN) != 0)
            accept_one();
        std::erase_if(connections_,
                      [this](const std::unique_ptr<Connection> &connection)
                      {
                          if (!connection->dead)
                              return false;
                          close(connection->socket);
                          if (connection->viewer != 0)
                          {
                              viewers_.fetch_sub(1);
                              const std::lock_guard lock(mutex_);
                              events_.push_back({Event::Kind::left, connection->viewer, {}});
                          }
                          return true;
                      });
    }
    // 1001: going away.
    for (const auto &connection : connections_)
    {
        if (connection->viewer != 0 && connection->sent == connection->out.size())
        {
            connection->out.clear();
            connection->sent = 0;
            append_frame(connection->out, 8, "\x03\xe9", "");
            flush(*connection);
        }
        close(connection->socket);
    }
    connections_.clear();
    viewers_.store(0);
}

void Server::accept_one()
{
    const int socket = accept4(listener_, nullptr, nullptr, SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (socket < 0)
        return;
    if (connections_.size() >= kMaxConnections)
    {
        close(socket);
        return;
    }
    const int on = 1;
    (void)setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    auto connection = std::make_unique<Connection>();
    connection->socket = socket;
    connection->deadline = now_seconds() + kRequestSeconds;
    connections_.push_back(std::move(connection));
}

void Server::receive(Connection &connection)
{
    char bytes[16384];
    const ssize_t count = recv(connection.socket, bytes, sizeof(bytes), 0);
    if (count == 0 || (count < 0 && errno != EAGAIN && errno != EINTR))
    {
        connection.dead = true;
        return;
    }
    if (count < 0 || connection.closing)
        return;
    connection.in.append(bytes, static_cast<std::size_t>(count));
    if (connection.viewer == 0)
        answer(connection);
    if (connection.viewer != 0)
        read_messages(connection);
}

void Server::answer(Connection &connection)
{
    const std::size_t end = connection.in.find("\r\n\r\n");
    const auto reply = [&](const char *status, const char *type, std::string_view body)
    {
        connection.out = response(status, type, body);
        connection.closing = true;
    };
    if (end == std::string::npos || end > kMaxRequest)
    {
        if (connection.in.size() > kMaxRequest)
            reply("431 Request Header Fields Too Large", "text/plain", "request too large\n");
        return;
    }
    const Request request = parse_request(std::string_view(connection.in).substr(0, end + 2));
    connection.in.erase(0, end + 4);
    if (!request.valid)
        return reply("400 Bad Request", "text/plain", "bad request\n");
    if (!host_allowed(request.host, options_.hosts))
        return reply("403 Forbidden", "text/plain",
                     "This name is not allowed. Open the page as localhost, or start the preview "
                     "with --allow-host NAME.\n");
    if (request.has_origin && !origin_allowed(request.origin, request.host))
        return reply("403 Forbidden", "text/plain", "not from this page\n");
    if (request.method != "GET")
        return reply("405 Method Not Allowed", "text/plain", "GET only\n");
    if (request.path == "/live")
    {
        // A browser always sends the Origin here: without one it is not the page.
        if (!request.has_origin)
            return reply("403 Forbidden", "text/plain", "no origin\n");
        if (request.upgrade != "websocket" || request.version != "13" || request.key.empty())
            return reply("426 Upgrade Required", "text/plain", "WebSocket only\n");
        connection.out = "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                         "Connection: Upgrade\r\nSec-WebSocket-Accept: " +
                         accept_key(request.key) + "\r\n\r\n";
        connection.viewer = next_viewer_++;
        viewers_.fetch_add(1);
        const std::lock_guard lock(mutex_);
        events_.push_back({Event::Kind::joined, connection.viewer, {}});
        return;
    }
    // The only files there are.
    constexpr struct
    {
        const char *path, *file, *type;
    } kFiles[] = {{"/", "page.html", "text/html; charset=utf-8"},
                  {"/page.css", "page.css", "text/css; charset=utf-8"},
                  {"/page.js", "page.js", "text/javascript; charset=utf-8"}};
    for (const auto &file : kFiles)
        if (request.path == file.path)
        {
            // Read each time: a change to the page shows at the next reload.
            std::ifstream stream(options_.page_dir + "/" + file.file, std::ios::binary);
            const std::string body((std::istreambuf_iterator<char>(stream)), {});
            if (!body.empty())
                return reply("200 OK", file.type, body);
        }
    reply("404 Not Found", "text/plain", "not found\n");
}

void Server::read_messages(Connection &connection)
{
    const auto refuse = [&](std::string_view code)
    {
        append_frame(connection.out, 8, code, "");
        connection.closing = true;
    };
    while (!connection.closing)
    {
        const auto *bytes = reinterpret_cast<const unsigned char *>(connection.in.data());
        const std::size_t have = connection.in.size();
        if (have < 2)
            return;
        const unsigned opcode = bytes[0] & 0x0f;
        std::size_t size = bytes[1] & 0x7f, at = 2;
        // Whole, masked messages without extensions: all the page sends.
        if ((bytes[0] & 0xf0) != 0x80 || (bytes[1] & 0x80) == 0)
            return refuse("\x03\xea");
        if (size == 127)
            return refuse("\x03\xf1");
        if (size == 126)
        {
            if (have < 4)
                return;
            size = static_cast<std::size_t>(bytes[2]) << 8 | bytes[3];
            at = 4;
        }
        if (size > kMaxMessage)
            return refuse("\x03\xf1");
        if (have < at + 4 + size)
            return;
        std::string text = connection.in.substr(at + 4, size);
        for (std::size_t i = 0; i < size; ++i)
            text[i] = static_cast<char>(static_cast<unsigned char>(text[i]) ^ bytes[at + i % 4]);
        connection.in.erase(0, at + 4 + size);
        if (opcode == 8)
        {
            append_frame(connection.out, 8, std::string_view(text).substr(0, 2), "");
            connection.closing = true;
        }
        else if (opcode == 9)
            append_frame(connection.out, 10, text.substr(0, 125), "");
        else if (opcode == 1 && text == "drawn")
            connection.undrawn -= connection.undrawn != 0 ? 1 : 0;
        else if (opcode == 1)
        {
            const std::lock_guard lock(mutex_);
            // The frame loop empties this 60 times a second; a flood is not kept.
            if (events_.size() < 4096)
                events_.push_back({Event::Kind::message, connection.viewer, std::move(text)});
        }
        else if (opcode != 10)
            return refuse("\x03\xeb");
    }
}

void Server::fill(Connection &connection)
{
    if (connection.closing)
        return;
    std::shared_ptr<const Picture> picture;
    {
        const std::lock_guard lock(mutex_);
        if (connection.announcement != announcement_number_)
        {
            connection.announcement = announcement_number_;
            append_frame(connection.out, 1, announcement_, "");
        }
        picture = picture_;
    }
    if (!picture || picture->number == connection.picture || connection.undrawn >= kMaxUndrawn)
        return;
    connection.picture = picture->number;
    ++connection.undrawn;
    std::uint32_t seen = 0;
    for (const auto &[viewer, message] : picture->seen)
        if (viewer == connection.viewer)
            seen = message;
    char head[4];
    for (int i = 0; i < 4; ++i)
        head[i] = static_cast<char>(seen >> (8 * i));
    append_frame(connection.out, 2, std::string_view(head, 4), picture->jpeg);
}

void Server::flush(Connection &connection)
{
    while (connection.sent < connection.out.size())
    {
        const ssize_t count = send(connection.socket, connection.out.data() + connection.sent,
                                   connection.out.size() - connection.sent, MSG_NOSIGNAL);
        if (count < 0)
        {
            if (errno == EINTR)
                continue;
            if (errno != EAGAIN)
                connection.dead = true;
            return;
        }
        connection.sent += static_cast<std::size_t>(count);
    }
    connection.out.clear();
    connection.sent = 0;
    connection.dead = connection.closing;
}

} // namespace live
