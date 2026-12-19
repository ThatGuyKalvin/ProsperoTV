/* ProsperoTV - native PS5 IPTV client derived from ps5-native-app-boilerplate.
 * Copyright (C) 2026 ThatGuyKalvin
 * SPDX-License-Identifier: GPL-3.0-or-later */

#ifndef IPTV_ORIGIN_H
#define IPTV_ORIGIN_H

#include "iptv_http.h"

#include <cstddef>
#include <string>
#include <string_view>

namespace iptv
{

// Where `url` continues after server address `base` (same origin, base path on '/'), else npos.
std::size_t UrlOnBase(std::string_view url, std::string_view base);
// `url` with server address `from` replaced by `to`; false when `url` is not on `from`.
bool RebaseUrl(std::string_view url, std::string_view from, std::string_view to, std::string *out);
// A failure that says the server could not be reached, not that it refused.
bool ConnectionFailure(http::Status status, int http_status, int native_error);
// `url` moved to the address after the one it is on, wrapping; `origin` is that address.
bool NextOriginAlias(std::string_view url, const std::string *bases, std::size_t count,
                     std::string *out, std::string *origin);

} // namespace iptv

#endif
