// ProsperoTV - The key tables pinned to kKeysVersion.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/channel_copy.hpp"
#include "tv/title_keys.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <iterator>

namespace
{

struct Pin
{
    std::uint32_t version;
    std::uint64_t title;
    std::uint64_t copy;
};

// One pin per kKeysVersion, oldest first. The store (4b) keeps keys: a table
// change that fails this test MUST bump kKeysVersion and add a pin, never edit
// an old one.
constexpr Pin kPins[] = {
    {1, 0xc6a922e3d50c48adull, 0x8f155d9810f5a217ull},
};

TEST(Keys, TablesArePinnedToTheVersion)
{
    const Pin &current = kPins[std::size(kPins) - 1];
    EXPECT_EQ(ptv::kKeysVersion, current.version);
    EXPECT_EQ(ptv::title_tables_fingerprint(), current.title)
        << std::hex << ptv::title_tables_fingerprint();
    EXPECT_EQ(ptv::copy_tables_fingerprint(), current.copy)
        << std::hex << ptv::copy_tables_fingerprint();
    for (std::size_t at = 1; at < std::size(kPins); ++at)
    {
        EXPECT_EQ(kPins[at].version, kPins[at - 1].version + 1);
        EXPECT_FALSE(kPins[at].title == kPins[at - 1].title &&
                     kPins[at].copy == kPins[at - 1].copy);
    }
}

TEST(Keys, TheDigestEndsEachEntry)
{
    ptv::TableDigest a;
    a.add("ab");
    a.add("c");
    ptv::TableDigest b;
    b.add("a");
    b.add("bc");
    EXPECT_NE(a.hash, b.hash);
    ptv::TableDigest c;
    c.add("ab");
    c.add("c");
    EXPECT_EQ(a.hash, c.hash);
    ptv::TableDigest d;
    d.add(std::uint64_t{12});
    ptv::TableDigest e;
    e.add("12");
    EXPECT_EQ(d.hash, e.hash);
}

} // namespace
