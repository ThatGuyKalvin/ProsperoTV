// ProsperoTV - The words for status and notice codes, in the interface's language.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/status_codes.hpp"
#include <string>
#include <vector>

namespace ptv
{
struct Notice;

std::string status_text(VodStatus code, const std::vector<std::string> &args = {});
std::string status_text(ModelStatus code, const std::vector<std::string> &args = {});
template <class Code> std::string status_text(const StatusLine<Code> &line)
{
    auto text = status_text(line.code, line.args);
    for (const Code then : line.then)
        text += " " + status_text(then);
    return text;
}

struct NoticeText
{
    std::string title, body;
};
NoticeText notice_text(const Notice &notice);

// The English keys, for tests: nullptr for a code with none.
const char *status_key(VodStatus code);
const char *status_key(ModelStatus code);
const char *notice_key(NoticeCode code, bool body);
std::vector<const char *> status_keys();
} // namespace ptv
