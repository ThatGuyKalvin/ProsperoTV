// ProsperoTV - DASH segment addressing and on-demand ISO BMFF indexes.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "iptv_dash_internal.h"
#include "iptv_http.h"

#include <algorithm>
#include <numeric>
#include <tuple>

namespace iptv::dash
{
std::string Resolve(std::string_view base, std::string_view path)
{
    if (base.size() > http::kMaxUrlBytes || path.size() > http::kMaxUrlBytes ||
        path.find('\0') != path.npos || base.find('\0') != base.npos)
        return {};
    if (path.empty())
        return std::string(base);
    char url[http::kMaxUrlBytes + 1];
    if (http::ResolveRedirectUrl(std::string(base).c_str(), std::string(path).c_str(), url,
                                 sizeof(url)) != http::Status::ok)
        return {};
    return url;
}

namespace
{
bool AppendNumber(std::string &url, std::int64_t value, std::string_view format)
{
    unsigned width = 0;
    char type = 'd';
    if (!format.empty())
    {
        type = format.back();
        if (format.front() != '%' || format.size() < 2 || format.size() > 6 ||
            std::string_view("diuoxX").find(type) == format.npos)
            return false;
        format = format.substr(1, format.size() - 2);
        if (!format.empty() && (!Integer(format, width) || width > 64))
            return false;
    }
    const int base = type == 'o' ? 8 : type == 'x' || type == 'X' ? 16 : 10;
    char digits[32];
    const auto last = std::to_chars(digits, digits + sizeof(digits), value, base);
    if (last.ec != std::errc{})
        return false;
    if (type == 'X')
        for (char *at = digits; at < last.ptr; ++at)
            if (*at >= 'a' && *at <= 'f')
                *at -= 'a' - 'A';
    const auto length = static_cast<unsigned>(last.ptr - digits);
    if (width > length)
        url.append(width - length, '0');
    url.append(digits, length);
    return true;
}

Time Presentation(const Track &track, Wide tick)
{
    // Subtract before scaling. Epoch-based media clocks can exceed the exact
    // integer range of a double even for a two-second segment.
    const Wide ticks = tick - track.presentation_offset + track.delta;
    const Wide us = track.period_start_us + ticks * second / track.timescale;
    return static_cast<Time>(std::clamp<Wide>(us, -maximum, maximum));
}

Time RunEnd(const Track &track, const Run &run)
{
    return Presentation(track, run.tick + Wide(run.count) * run.duration);
}

Resource Locate(const Track &track, const Resource &resource, std::size_t route)
{
    if (route >= track.routes.size())
        return {};
    const auto &base = track.routes[route].base;
    if (resource.xml_base.empty())
        return {Resolve(base, resource.url), resource.range};
    const auto local = Resolve(base, resource.xml_base);
    return local.empty() ? Resource{} : Resource{Resolve(local, resource.url), resource.range};
}

class BoxReader
{
  public:
    explicit BoxReader(std::span<const std::uint8_t> bytes) : bytes_(bytes)
    {
    }

    bool read(unsigned count, std::int64_t &out)
    {
        if (bytes_.size() < count || (count == 8 && (bytes_.front() & 0x80)))
            return false;
        out = 0;
        for (const auto byte : bytes_.first(count))
            out = out * 256 + byte;
        bytes_ = bytes_.subspan(count);
        return true;
    }

  private:
    std::span<const std::uint8_t> bytes_;
};
} // namespace

std::string Expand(std::string_view text, const Track &track, const Segment *ref,
                   bool *uses_subnumber)
{
    std::string result;
    while (!text.empty() && result.size() <= http::kMaxUrlBytes)
    {
        const auto mark = text.find('$');
        result.append(text.substr(0, mark));
        if (mark == text.npos)
            break;
        text.remove_prefix(mark + 1);
        const auto end = text.find('$');
        if (end == text.npos)
            return {};
        auto token = text.substr(0, end);
        text.remove_prefix(end + 1);
        if (token.empty())
            result += '$';
        else if (token == "RepresentationID" && !track.id.empty())
            result += track.id;
        else
        {
            const auto name = token.substr(0, token.find('%'));
            std::int64_t value;
            if (name == "Bandwidth")
                value = track.bandwidth;
            else if (name == "Number" && ref)
                value = ref->number;
            else if (name == "Time" && ref)
                value = ref->tick - track.template_offset;
            else if (name == "SubNumber" && ref)
            {
                if (uses_subnumber)
                    *uses_subnumber = true;
                value = ref->sub_number;
            }
            else
                return {};
            if (value < 0 || !AppendNumber(result, value, token.substr(name.size())))
                return {};
        }
    }
    if (result.size() > http::kMaxUrlBytes)
        return {};
    return result;
}

std::optional<Segment> Track::next(Time position, Time limit) const
{
    if (address == Address::single)
    {
        const auto last = period_end_us.value_or(maximum);
        if (std::max(position, period_start_us) < std::min(limit, last))
            return Segment{1, 0, period_start_us, last, true};
        return {};
    }
    if (!runs || timescale <= 0)
        return {};
    position = std::max(position, period_start_us);
    limit = std::min(limit, period_end_us.value_or(maximum));
    if (position >= limit)
        return {};
    auto row = std::partition_point(runs->begin(), runs->end(), [&](const Run &run)
                                    { return Presentation(*this, run.tick) <= position; });
    if (row != runs->begin() && RunEnd(*this, *(row - 1)) > position)
        --row;
    if (row == runs->end())
        return {};
    // Find the last tick whose presentation time rounds down to position.
    const Wide before = (Wide(position - period_start_us) + 1) * timescale;
    const Wide tick = (before - 1) / second + presentation_offset - delta;
    const auto skip = static_cast<std::int64_t>(
        std::clamp<Wide>((tick - row->tick) / row->duration, 0, row->count - 1));
    const Wide raw = row->tick + Wide(skip) * row->duration;
    const auto start = std::max(period_start_us, Presentation(*this, raw));
    auto end = std::min(period_end_us.value_or(maximum), Presentation(*this, raw + row->duration));
    // A non-integral negative repeat ends at the next explicit S@t.
    if (row + 1 != runs->end() && skip + 1 == row->count)
        end = std::min(end, Presentation(*this, (row + 1)->tick));
    if (start >= limit || end <= position || start >= end)
        return {};
    Segment result{row->number + skip, static_cast<Time>(raw), start, end, row->independent};
    if (!default_parts)
        return result;

    // Divide the original, unclipped interval directly in the MPD clock.
    // A rounded part duration would drift, and clipping first would renumber
    // the remaining URLs when a Period cuts through a segment.
    const unsigned parts = row->parts ? row->parts : default_parts;
    if (parts > max_subsegments || Wide(row->duration) * second < Wide(timescale) * parts)
        return {};
    const Wide origin = raw - presentation_offset + delta;
    const Wide span = Wide(row->duration) * second;
    const Wide elapsed = before - origin * second;
    const auto sub =
        static_cast<unsigned>(std::clamp<Wide>((elapsed * parts - 1) / span, 0, parts - 1));
    const auto boundary = [&](unsigned n)
    {
        const Wide time =
            period_start_us + (origin * parts * second + span * n) / (Wide(timescale) * parts);
        return static_cast<Time>(std::clamp<Wide>(time, -maximum, maximum));
    };
    result.parent_start_us = start;
    result.parent_end_us = end;
    result.start_us = std::max(start, boundary(sub));
    result.end_us = std::min(end, boundary(sub + 1));
    if (result.start_us >= limit || result.end_us <= position || result.start_us >= result.end_us)
        return {};
    result.parts = parts;
    result.sub_number = sub;
    result.independent =
        row->independent &&
        (!sub || kind != Kind::video || (independent_cadence && sub % independent_cadence == 0));
    return result;
}

std::optional<Time> Track::end() const
{
    if (address == Address::single)
        return period_end_us;
    if (!runs || runs->empty())
        return {};
    if (open_ended)
        return period_end_us;
    const auto last = RunEnd(*this, runs->back());
    if (!period_end_us && last == maximum)
        return {};
    return std::min(period_end_us.value_or(maximum), last);
}

Resource Track::init(std::size_t route) const
{
    return Locate(*this, initialization, route);
}

Resource Track::index_resource(std::size_t route) const
{
    return Locate(*this, index, route);
}

Resource Track::segment(const Segment &ref, std::size_t route) const
{
    if (address == Address::single)
        return Locate(*this, {}, route);
    if (entries)
    {
        if (ref.number < first_number ||
            static_cast<std::size_t>(ref.number - first_number) >= entries->size())
            return {};
        return Locate(*this, (*entries)[ref.number - first_number], route);
    }
    const auto path = Expand(media, *this, &ref);
    return path.empty() ? Resource{} : Locate(*this, {path, {}}, route);
}

bool Track::attach_sidx(std::span<const std::uint8_t> bytes, std::int64_t object_size)
{
    if (address != Address::base || !index.range || bytes.size() > max_index_bytes ||
        index.range->first < 0 || index.range->last >= object_size ||
        index.range->last - index.range->first + 1 != static_cast<Time>(bytes.size()))
        return false;
    std::size_t offset = 0;
    for (unsigned boxes = 0; offset < bytes.size() && boxes < 64; ++boxes)
    {
        BoxReader box(bytes.subspan(offset));
        Time size, type;
        if (!box.read(4, size) || !box.read(4, type))
            return false;
        const int header = size == 1 ? 16 : 8;
        if (header == 16 && !box.read(8, size))
            return false;
        if (size < header || size > static_cast<Time>(bytes.size() - offset))
            return false;
        offset += size;
        if (type != 0x73696478) // sidx
            continue;
        Time version, flags, id, scale, earliest, skip, reserved, count;
        if (!box.read(1, version) || version > 1 || !box.read(3, flags) || flags ||
            !box.read(4, id) || !box.read(4, scale) || scale == 0 ||
            !box.read(version ? 8 : 4, earliest) || !box.read(version ? 8 : 4, skip) ||
            !box.read(2, reserved) || !box.read(2, count) || !count || count > 4096 ||
            size != header + (version ? 32 : 24) + 12 * count)
            return false;
        const auto divisor = std::gcd(scale, timescale);
        const Wide factor = timescale / divisor;
        const Wide common = scale * factor;
        const Wide pto = Wide(presentation_offset) * (scale / divisor);
        if (common > maximum || pto > maximum)
            return false;
        auto grid = std::make_shared<std::vector<Run>>();
        auto urls = std::make_shared<std::vector<Resource>>();
        Wide at = index.range->first + Wide(offset) + skip;
        Wide tick = earliest * factor;
        for (Time i = 0; i < count; ++i)
        {
            Time length, duration, sap;
            if (!box.read(4, length) || length <= 0 || length >= 0x80000000 ||
                !box.read(4, duration) || !duration || !box.read(4, sap) ||
                at + length > object_size || tick + duration * factor > maximum)
                return false;
            urls->push_back({{}, Range{static_cast<Time>(at), static_cast<Time>(at + length - 1)}});
            grid->push_back({static_cast<Time>(tick), static_cast<Time>(duration * factor), 1,
                             i + 1, (sap >> 31) && ((sap >> 28) & 7) <= 2});
            tick += duration * factor;
            at += length;
        }
        timescale = static_cast<Time>(common);
        presentation_offset = static_cast<Time>(pto);
        runs = std::move(grid);
        entries = std::move(urls);
        first_number = 1;
        return true;
    }
    return false;
}

const Track *Period::select(Kind kind, std::string_view language, std::int64_t max_bandwidth) const
{
    const Track *best = nullptr;
    const auto rank = [&](const Track &t)
    {
        const auto family = [](std::string_view tag) { return tag.substr(0, tag.find('-')); };
        const int match = language.empty()                         ? 0
                          : t.language == language                 ? 2
                          : family(t.language) == family(language) ? 1
                                                                   : 0;
        const bool within = max_bandwidth <= 0 || t.bandwidth <= max_bandwidth;
        return std::tuple(match, !t.commentary, t.main, within, within ? t.bandwidth : -t.bandwidth,
                          t.height);
    };
    for (const auto &track : tracks)
        if (track.kind == kind && (!best || rank(track) > rank(*best)))
            best = &track;
    return best;
}
} // namespace iptv::dash
