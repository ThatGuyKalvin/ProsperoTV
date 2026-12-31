// ProsperoTV - Merges sorted store pages from several sources into one list, by name.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/list_merge.hpp"

namespace ptv::merge
{
bool Floor::keeps(Name key, std::size_t at) const
{
    if (key.fold != fold)
        return key.fold > fold;
    if (key.id != id)
        return key.id > id;
    return past ? at > lane : at >= lane;
}

Mark seek(std::string_view fold, std::string_view id, std::size_t lane, std::size_t lanes)
{
    Mark mark;
    mark.after.assign(lanes, store::Key::at_letter(fold));
    mark.from = {std::string(fold), std::string(id), lane, false};
    return mark;
}

std::string_view shorter(std::string_view fold, std::size_t chars)
{
    for (; chars > 0 && !fold.empty(); --chars)
    {
        auto end = fold.size() - 1;
        while (end > 0 && (static_cast<unsigned char>(fold[end]) & 0xc0u) == 0x80u)
            --end; // continuation bytes
        fold = fold.substr(0, end);
    }
    return fold;
}

namespace
{
std::uint32_t first_code_point(std::string_view text)
{
    const auto byte = [&](std::size_t at)
    { return at < text.size() ? static_cast<unsigned char>(text[at]) & 0x3fu : 0u; };
    const auto lead = static_cast<unsigned char>(text[0]);
    if (lead < 0xc0u)
        return lead;
    if (lead < 0xe0u)
        return (lead & 0x1fu) << 6 | byte(1);
    if (lead < 0xf0u)
        return (lead & 0x0fu) << 12 | byte(1) << 6 | byte(2);
    return (lead & 0x07u) << 18 | byte(1) << 12 | byte(2) << 6 | byte(3);
}
std::string utf8(std::uint32_t code)
{
    if (code >= 0xd800u && code <= 0xdfffu)
        code = 0xd7ffu;
    std::string out;
    if (code < 0x80u)
        out += static_cast<char>(code);
    else if (code < 0x800u)
    {
        out += static_cast<char>(0xc0u | code >> 6);
        out += static_cast<char>(0x80u | (code & 0x3fu));
    }
    else if (code < 0x10000u)
    {
        out += static_cast<char>(0xe0u | code >> 12);
        out += static_cast<char>(0x80u | (code >> 6 & 0x3fu));
        out += static_cast<char>(0x80u | (code & 0x3fu));
    }
    else
    {
        out += static_cast<char>(0xf0u | code >> 18);
        out += static_cast<char>(0x80u | (code >> 12 & 0x3fu));
        out += static_cast<char>(0x80u | (code >> 6 & 0x3fu));
        out += static_cast<char>(0x80u | (code & 0x3fu));
    }
    return out;
}
} // namespace

Aim::Aim(std::string_view fold) : fold_(fold)
{
    prefix_ = std::string(shorter(fold_, cut_));
    if (prefix_.empty())
        earlier();
}

void Aim::earlier()
{
    if (top_)
        return;
    if (code_ == 0)
    {
        if (first_ == 0) // still cutting
        {
            cut_ *= 2;
            prefix_ = std::string(shorter(fold_, cut_));
            if (!prefix_.empty())
                return;
        }
        first_ = fold_.empty() ? 0 : first_code_point(fold_);
        code_ = first_;
    }
    constexpr std::uint32_t kPastZ = 'z' + 1;
    if (first_ >= 0x80u && code_ > kPastZ && steps_ >= 8)
        code_ = kPastZ;
    else if (code_ > 'a' && code_ <= kPastZ)
        --code_; // ASCII letters one at a time
    else
    {
        if (++steps_ > 8)
            stride_ *= 2;
        code_ = code_ > stride_ ? code_ - stride_ : 0;
    }
    if (code_ >= 0xd800u && code_ <= 0xdfffu)
        code_ = 0xd7ffu; // no surrogates
    prefix_ = code_ > 0 ? utf8(code_) : std::string();
    top_ = prefix_.empty();
}

void Ring::keep(Mark mark)
{
    marks_[(first_ + count_) % kMost] = std::move(mark);
    if (count_ < kMost)
        ++count_;
    else
        first_ = (first_ + 1) % kMost;
}

std::optional<Mark> Ring::back()
{
    if (count_ == 0)
        return std::nullopt;
    --count_;
    return std::move(marks_[(first_ + count_) % kMost]);
}
} // namespace ptv::merge
