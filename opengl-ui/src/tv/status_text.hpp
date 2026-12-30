// ProsperoTV - The words for status and notice codes, in the interface's language.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "tv/status_codes.hpp"
#include <string>
#include <utility>
#include <vector>

namespace ptv
{
struct Notice;

std::string status_text(VodStatus code, const std::vector<std::string> &args = {});
std::string status_text(ModelStatus code, const std::vector<std::string> &args = {});
std::string status_text(const StatusLine<ModelStatus> &line);
template <class Code> std::string status_text(const StatusLine<Code> &line)
{
    auto text = status_text(line.code, line.args);
    for (const Code then : line.then)
        text += " " + status_text(then);
    return text;
}

// A scheduled job's saved result: worded when it is one of the app's, else (a path) as it is.
std::string job_result_text(const std::string &saved);

struct NoticeText
{
    std::string title, body;
};
NoticeText notice_text(const Notice &notice);

// For tests: a code's one English key (nullptr for none), whether it has a wording, every key
// that is not counted.
const char *status_key(VodStatus code);
const char *status_key(ModelStatus code);
bool status_worded(ModelStatus code);
bool notice_worded(NoticeCode code);
std::vector<const char *> status_keys();
// For tests: the one and other forms of every counted wording.
std::vector<std::pair<const char *, const char *>> status_plurals();
} // namespace ptv
