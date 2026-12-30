// ProsperoTV - Status and notice codes keep their keys and their translations.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/i18n.hpp"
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
    EXPECT_TRUE(unknown.empty()) << *unknown.begin();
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
