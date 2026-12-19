// ProsperoTV - Source fingerprints and server address comparison.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/source_identity.hpp"
#include "iptv_catalog.h"
#include "iptv_source_state.h"
#include "iptv_xtream.h"

namespace ptv
{
std::uint64_t portal_fingerprint(std::string_view url, std::string_view mac)
{
    return iptv::CustomSourceId("portal\n" + std::string(url) + "\n" + std::string(mac));
}

std::uint64_t local_tv_fingerprint(int kind, std::string_view url, std::string_view username)
{
    return iptv::CustomSourceId("local-tv:" + std::to_string(kind) + ":" + std::string(url) + ":" +
                                std::string(username));
}

std::uint64_t legacy_fingerprint(const SavedSource &source)
{
    switch (source.kind)
    {
    case 1:
        return iptv::CustomSourceId(source.url);
    case 2:
        return iptv::XtreamSourceId({source.url, source.username, source.password});
    case 3:
        return portal_fingerprint(source.url, source.mac);
    case 4:
    case 5:
        return local_tv_fingerprint(source.kind, source.url, source.username);
    default:
        return kBuiltInFingerprint;
    }
}

std::string canonical_address(int kind, std::string_view url)
{
    std::string text(url), normalized;
    if (kind == 2 && iptv::NormalizeXtreamServerUrl(text, &normalized))
        text = std::move(normalized);
    else if (iptv::CanonicalizeStreamUrl(text, &normalized))
        text = std::move(normalized);
    else
        return text;
    // CanonicalizeStreamUrl already lowercased the scheme and host.
    const auto scheme_end = text.find("://");
    if (scheme_end == std::string::npos)
        return text;
    const auto start = scheme_end + 3;
    auto end = text.find_first_of("/?#", start);
    if (end == std::string::npos)
        end = text.size();
    const std::string_view port = text.compare(0, scheme_end, "https") == 0 ? ":443" : ":80";
    const std::string_view authority(text.data() + start, end - start);
    if (authority.size() > port.size() && authority.ends_with(port) &&
        authority[authority.size() - port.size() - 1] != ':')
        text.erase(end - port.size(), port.size());
    return text;
}

bool same_address(int kind, std::string_view a, std::string_view b)
{
    return a == b || canonical_address(kind, a) == canonical_address(kind, b);
}
} // namespace ptv
