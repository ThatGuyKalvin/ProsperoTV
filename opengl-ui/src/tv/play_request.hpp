// ProsperoTV - What the player is asked to open.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/portal.hpp"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace ptv
{
// What the player is asked to open: the channel's addresses, best first.
struct PlayRequest
{
    std::string channel_id;
    std::string channel_name;
    std::vector<std::string> urls;
    std::string user_agent;
    std::string referrer;
    std::string authorization, credential_origin, extra_headers;
    std::uint64_t source_id = 0;
    std::int64_t library_source = 0; // the row it was shown from, for what is kept afterwards
    bool reconnect_live = false;
    bool live = false;
    bool record_channel_result = true;
    bool on_demand = false;
    std::uint64_t start_position_us = 0;
    std::string series_id;
    PortalCredentials portal;
    std::string portal_command;
    // Multi-address source: its row, per-candidate credential origins, addresses in order.
    std::int64_t source_row = 0;
    std::vector<std::string> candidate_origins, host_bases;
    const std::string &origin_for(std::size_t candidate) const
    {
        return candidate < candidate_origins.size() && !candidate_origins[candidate].empty()
                   ? candidate_origins[candidate]
                   : credential_origin;
    }
};
} // namespace ptv
