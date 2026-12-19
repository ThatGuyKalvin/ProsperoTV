/* ProsperoTV - native PS5 IPTV client derived from ps5-native-app-boilerplate.
 * Copyright (C) 2026 ThatGuyKalvin
 * SPDX-License-Identifier: GPL-3.0-or-later */

#include "iptv_origin.h"

#include <cctype>

namespace iptv
{
namespace
{

struct Parts
{
    std::string scheme, host;
    unsigned port = 0;
    std::size_t path_begin = 0, path_end = 0;
};

std::string Lower(std::string_view text)
{
    std::string out(text);
    for (auto &c : out)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return out;
}

bool Parse(std::string_view url, Parts *parts)
{
    const auto scheme_end = url.find("://");
    if (scheme_end == std::string_view::npos || scheme_end == 0)
        return false;
    parts->scheme = Lower(url.substr(0, scheme_end));
    if (parts->scheme != "http" && parts->scheme != "https")
        return false;
    const auto begin = scheme_end + 3;
    auto end = url.find_first_of("/?#", begin);
    if (end == std::string_view::npos)
        end = url.size();
    auto authority = url.substr(begin, end - begin);
    if (const auto at = authority.rfind('@'); at != std::string_view::npos)
        authority = authority.substr(at + 1);
    if (authority.empty())
        return false;
    std::string_view host = authority, port;
    if (authority.front() == '[')
    {
        const auto close = authority.find(']');
        if (close == std::string_view::npos)
            return false;
        host = authority.substr(0, close + 1);
        const auto rest = authority.substr(close + 1);
        if (!rest.empty() && rest.front() != ':')
            return false;
        port = rest.empty() ? rest : rest.substr(1);
    }
    else if (const auto colon = authority.rfind(':'); colon != std::string_view::npos)
    {
        host = authority.substr(0, colon);
        port = authority.substr(colon + 1);
    }
    if (host.empty())
        return false;
    parts->host = Lower(host);
    parts->port = parts->scheme == "https" ? 443u : 80u;
    if (!port.empty())
    {
        unsigned value = 0;
        for (const char c : port)
        {
            if (c < '0' || c > '9' || value > 6553u)
                return false;
            value = value * 10u + static_cast<unsigned>(c - '0');
        }
        if (value == 0 || value > 65535u)
            return false;
        parts->port = value;
    }
    parts->path_begin = end;
    parts->path_end = url.find_first_of("?#", end);
    if (parts->path_end == std::string_view::npos)
        parts->path_end = url.size();
    return true;
}

std::string_view TrimSlashes(std::string_view text)
{
    while (!text.empty() && text.back() == '/')
        text.remove_suffix(1);
    return text;
}

} // namespace

std::size_t UrlOnBase(std::string_view url, std::string_view base)
{
    Parts at, on;
    base = TrimSlashes(base);
    if (!Parse(url, &at) || !Parse(base, &on) || on.path_end != base.size() ||
        at.scheme != on.scheme || at.host != on.host || at.port != on.port)
        return std::string_view::npos;
    const auto base_path = base.substr(on.path_begin);
    const auto path = url.substr(at.path_begin, at.path_end - at.path_begin);
    if (!path.starts_with(base_path) ||
        (path.size() != base_path.size() && path[base_path.size()] != '/'))
        return std::string_view::npos;
    return at.path_begin + base_path.size();
}

bool RebaseUrl(std::string_view url, std::string_view from, std::string_view to, std::string *out)
{
    const auto rest = UrlOnBase(url, from);
    Parts target;
    to = TrimSlashes(to);
    if (!out || rest == std::string_view::npos || !Parse(to, &target) ||
        target.path_end != to.size())
        return false;
    out->assign(to);
    out->append(url.substr(rest));
    return true;
}

bool ConnectionFailure(http::Status status, int http_status, int native_error)
{
    switch (status)
    {
    case http::Status::request_failed:
        // -10042: aborted (a cancel); -10001/-10003: an address the client cannot use.
        return native_error != -10042 && native_error != -10001 && native_error != -10003;
    case http::Status::deadline_exceeded:
    case http::Status::read_failed:
    case http::Status::redirect_error:
        return true;
    case http::Status::http_status_error:
        return http_status >= 500 && http_status <= 599;
    default:
        return false;
    }
}

bool NextOriginAlias(std::string_view url, const std::string *bases, std::size_t count,
                     std::string *out, std::string *origin)
{
    if (!bases || !out || count < 2)
        return false;
    std::size_t on = count;
    for (std::size_t i = 0; i < count && on == count; ++i)
        if (UrlOnBase(url, bases[i]) != std::string_view::npos)
            on = i;
    if (on == count)
        return false;
    for (std::size_t step = 1; step < count; ++step)
    {
        const auto next = (on + step) % count;
        std::string moved;
        if (RebaseUrl(url, bases[on], bases[next], &moved) && moved != url)
        {
            *out = std::move(moved);
            if (origin)
                *origin = std::string(TrimSlashes(bases[next]));
            return true;
        }
    }
    return false;
}

} // namespace iptv
