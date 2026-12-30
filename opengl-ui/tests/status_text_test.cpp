// ProsperoTV - Status and notice codes keep their keys and their translations.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/status_text.hpp"
#include <gtest/gtest.h>
#include <array>
#include <set>
#include <string_view>

namespace
{
struct Translation
{
    const char *english;
    std::array<const char *, 6> texts;
};
const Translation translations[] = {
#include "tv/translations.inc"
#include "tv/translations_share.inc"
};
struct RtlTranslation
{
    const char *english;
    std::array<const char *, 2> texts;
};
const RtlTranslation rtl_translations[] = {
#include "tv/translations_rtl.inc"
};

// Said in English in every language at fa44ad4.
const std::set<std::string_view> untranslated = {
    "Choose a playlist or Xtream account in Sources to browse on-demand titles.",
    "Loading title details...",
    "On-demand titles from the playlist",
    "Saved sources searched offline",
    "Searching saved sources…",
    "Playback position could not be saved",
    "Programme schedules could not be opened",
    "Set up an Xtream account in Sources.",
    "Starting",
    "The USB playlist is no longer available",
    "The on-demand connection could not start.",
    "The playlist has no titles in this list.",
    "The provider metadata cache is full.",
    "Title details could not be downloaded.",
    "saved lists unavailable; refresh in Sources.",
};

TEST(StatusText, EveryKeyIsKnownToTheTranslations)
{
    std::set<std::string_view> known;
    for (const auto &entry : translations)
        known.emplace(entry.english);
    for (const auto &entry : rtl_translations)
        known.emplace(entry.english);
    std::set<std::string_view> unknown;
    for (const char *key : ptv::status_keys())
    {
        ASSERT_NE(key, nullptr);
        if (!known.contains(key))
            unknown.emplace(key);
    }
    EXPECT_EQ(unknown, untranslated);
}

TEST(StatusText, EveryCodeHasAKey)
{
    for (unsigned code = 1; code < static_cast<unsigned>(ptv::VodStatus::count); ++code)
    {
        const char *key = ptv::status_key(static_cast<ptv::VodStatus>(code));
        EXPECT_TRUE(key && *key) << "VodStatus " << code;
    }
    for (unsigned code = 1; code < static_cast<unsigned>(ptv::ModelStatus::count); ++code)
    {
        EXPECT_TRUE(ptv::status_worded(static_cast<ptv::ModelStatus>(code)))
            << "ModelStatus " << code;
    }
    for (unsigned code = 1; code < static_cast<unsigned>(ptv::NoticeCode::count); ++code)
    {
        EXPECT_TRUE(ptv::notice_worded(static_cast<ptv::NoticeCode>(code)))
            << "NoticeCode " << code;
    }
    EXPECT_EQ(ptv::status_key(ptv::VodStatus::none), nullptr);
    EXPECT_EQ(ptv::status_key(ptv::ModelStatus::none), nullptr);
    EXPECT_FALSE(ptv::status_worded(ptv::ModelStatus::none));
    EXPECT_FALSE(ptv::notice_worded(ptv::NoticeCode::text));
}
} // namespace
