// ProsperoTV - Source fingerprints and server address comparison.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/source_record.hpp"
#include <cstdint>
#include <string>
#include <string_view>

namespace ptv
{
// The fingerprint of the built-in list (kind 0).
inline constexpr std::uint64_t kBuiltInFingerprint = UINT64_C(0x4e4f4e45);
// Today's per-kind formula; the stored identity is seeded from it.
std::uint64_t legacy_fingerprint(const SavedSource &source);
std::uint64_t portal_fingerprint(std::string_view url, std::string_view mac);
std::uint64_t local_tv_fingerprint(int kind, std::string_view url, std::string_view username);
// Lowercased scheme and host, default port dropped; non-HTTP text is returned unchanged.
std::string canonical_address(int kind, std::string_view url);
bool same_address(int kind, std::string_view a, std::string_view b);
} // namespace ptv
