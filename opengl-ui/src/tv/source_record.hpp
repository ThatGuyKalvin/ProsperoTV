// ProsperoTV - A saved source and its addresses, as plain records.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace ptv
{
enum class RefreshSchedule : int
{
    daily,
    weekly,
    manual
};

struct AccountInfo
{
    std::int64_t expires_unix = -1;
    std::int64_t max_connections = -1;
    std::int64_t checked_unix = 0;
};

enum class HostHealth : int
{
    unknown,
    healthy,
    unhealthy
};
// One server address of a source; flags: 1 turned off by a credential change, 2 removed.
struct SourceHost
{
    std::string url;
    bool enabled = true;
    std::uint32_t flags = 0;
    HostHealth health{};
    std::int64_t last_ok = 0, last_fail = 0;
    std::string last_error;
    std::uint32_t failures = 0;
};
inline constexpr std::uint32_t kHostCredentialsChanged = 1, kHostRemoved = 2;

// IDs 1..4 are reserved for the original source slots. New sources use id 0
// until saved; an empty name is filled in with the default for its ID.
struct SavedSource
{
    std::int64_t id = 0;
    int kind = 0; // 0: no source, 1: playlist, 2: Xtream, 3: portal, 4: HDHomeRun, 5: Tvheadend
    std::string name;
    std::string url;
    std::string username;
    std::string password;
    std::string mac;
    RefreshSchedule schedule = RefreshSchedule::daily;
    AccountInfo account{};
    std::string user_agent{}, referrer{}, extra_headers{};
    // Filled from the library on load and save; save_source ignores both.
    std::vector<SourceHost> hosts{};
    std::uint64_t fingerprint = 0;
};
} // namespace ptv
