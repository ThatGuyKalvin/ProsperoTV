// ProsperoTV - Streaming DASH MPD reader.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "iptv_dash_internal.h"
#include "iptv_http.h"

#include <expat.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <map>
#include <tuple>

namespace iptv::dash
{
namespace
{
using View = std::string_view;
using Optional = std::optional<Time>;
constexpr View dash_namespace = "urn:mpeg:dash:schema:mpd:2011|";
constexpr View xml_base = "http://www.w3.org/XML/1998/namespace|base";
constexpr View xml_lang = "http://www.w3.org/XML/1998/namespace|lang";

View Trim(View text)
{
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == text.npos)
        return {};
    return text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
}

std::string Lower(View text)
{
    std::string result(text);
    for (auto &c : result)
        if (c >= 'A' && c <= 'Z')
            c += 'a' - 'A';
    return result;
}

// Parse a decimal once, without locale or floating point. Truncate only
// after applying the unit multiplier (e.g. fractional days).
Optional Decimal(View text, Time multiplier)
{
    const bool negative = text.starts_with('-');
    if (negative || text.starts_with('+'))
        text.remove_prefix(1);
    const auto dot = text.find('.');
    Time whole = 0;
    if (!Integer(text.substr(0, dot), whole) || whole < 0)
        return {};
    Wide value = Wide(whole) * multiplier;
    if (dot != text.npos)
    {
        auto fraction = text.substr(dot + 1);
        if (fraction.empty() || fraction.find_first_not_of("0123456789") != fraction.npos)
            return {};
        Time numerator = 0, denominator = 1;
        for (char c : fraction.substr(0, 18))
        {
            numerator = numerator * 10 + c - '0';
            denominator *= 10;
        }
        value += Wide(numerator) * multiplier / denominator;
    }
    if (value > maximum)
        return {};
    return static_cast<Time>(negative ? -value : value);
}

Optional Duration(View text)
{
    if (!text.starts_with('P'))
        return {};
    text.remove_prefix(1);
    Time total = 0;
    bool clock = false;
    int last = -1;
    while (!text.empty())
    {
        if (!clock && text.front() == 'T')
        {
            clock = true;
            text.remove_prefix(1);
        }
        const auto end = text.find_first_not_of("0123456789.");
        if (end == text.npos || end == 0)
            return {};
        const auto unit = View("DHMS").find(text[end]);
        if (unit == text.npos || (unit == 0) == clock || static_cast<int>(unit) <= last)
            return {};
        constexpr Time seconds[] = {86400, 3600, 60, 1};
        const auto value = Decimal(text.substr(0, end), seconds[unit] * second);
        if (!value || *value > maximum - total)
            return {};
        total += *value;
        last = static_cast<int>(unit);
        text.remove_prefix(end + 1);
    }
    return last < 0 ? Optional{} : total;
}

// DASH providers sometimes publish an unqualified time. Treat it as UTC,
// independently of the time zone of the viewer.
Optional Timestamp(View text)
{
    if (text.size() < 19 || text[4] != '-' || text[7] != '-' || text[10] != 'T' ||
        text[13] != ':' || text[16] != ':')
        return {};
    unsigned y, m, d, hour, minute, sec;
    if (!Integer(text.substr(0, 4), y) || !Integer(text.substr(5, 2), m) ||
        !Integer(text.substr(8, 2), d) || !Integer(text.substr(11, 2), hour) ||
        !Integer(text.substr(14, 2), minute) || !Integer(text.substr(17, 2), sec) || hour >= 24 ||
        minute >= 60 || sec >= 60)
        return {};
    using namespace std::chrono;
    const year_month_day date{year(static_cast<int>(y)), month(m), day(d)};
    if (!date.ok())
        return {};
    Time result =
        (sys_days(date).time_since_epoch().count() * 86400LL + hour * 3600 + minute * 60 + sec) *
        second;
    text.remove_prefix(19);
    if (text.starts_with('.'))
    {
        const auto end = text.find_first_not_of("0123456789", 1);
        const auto sub = Decimal("0" + std::string(text.substr(0, end)), second);
        if (!sub)
            return {};
        result += *sub;
        text.remove_prefix(end == text.npos ? text.size() : end);
    }
    if (text.empty() || text == "Z")
        return result;
    if (text.size() != 6 || (text.front() != '+' && text.front() != '-') || text[3] != ':' ||
        !Integer(text.substr(1, 2), hour) || !Integer(text.substr(4, 2), minute) || hour > 14 ||
        minute >= 60 || (hour == 14 && minute))
        return {};
    return result + (text.front() == '-' ? 1LL : -1LL) * (hour * 60 + minute) * 60 * second;
}

struct Attributes
{
    const char **items;
    View operator[](View name) const
    {
        for (auto a = items; *a; a += 2)
            if (name == a[0])
                return a[1];
        return {};
    }
};

bool Number(View text, Optional &field, Time minimum = 0)
{
    if (text.empty())
        return true;
    Time value;
    if (!Integer(text, value) || value < minimum)
        return false;
    field = value;
    return true;
}

bool ByteRange(View text, std::optional<Range> &range)
{
    if (text.empty())
        return true;
    const auto split = text.find('-');
    Range r{};
    if (split == text.npos || !Integer(text.substr(0, split), r.first) ||
        !Integer(text.substr(split + 1), r.last) || r.first < 0 || r.last < r.first ||
        r.last == maximum)
        return false;
    range = r;
    return true;
}

struct Availability
{
    Optional offset;
    std::optional<bool> complete;

    bool parse(Attributes attrs)
    {
        const auto value = attrs["availabilityTimeOffset"];
        if (!value.empty())
        {
            offset = value == "INF" ? maximum : Decimal(value, second);
            if (!offset)
                return false;
        }
        const auto flag = attrs["availabilityTimeComplete"];
        if (flag == "false" || flag == "0")
            complete = false;
        else if (flag == "true" || flag == "1")
            complete = true;
        else if (!flag.empty())
            return false;
        return true;
    }

    bool apply(Route &route) const
    {
        route.complete = complete.value_or(route.complete);
        if (offset == maximum || route.availability_offset_us == maximum)
            route.availability_offset_us = maximum;
        else if (offset && __builtin_add_overflow(route.availability_offset_us, *offset,
                                                  &route.availability_offset_us))
            return false;
        return true;
    }
};

struct Base
{
    std::string path, xml;
    Availability availability;
    bool valid = true;
};

struct Row
{
    Time start = -1, duration = 0, repeat = 0;
    std::string pattern;
    Time entry = 0;
    unsigned parts = 0;
};

struct Timeline
{
    bool has_parts = false;
    std::vector<Row> rows;
    std::map<std::string, std::vector<Row>, std::less<>> patterns;
};

struct Spec
{
    enum Type
    {
        none,
        templ,
        list,
        base
    } type = none;
    Optional scale, pto, first, last, duration, delta, parts;
    std::string media, xml;
    Resource init, index;
    bool has_init = false;
    Availability availability;
    std::shared_ptr<Timeline> timeline;
    std::shared_ptr<std::vector<Resource>> entries;

    void inherit(const Spec &parent)
    {
        if (type == none)
            *this = parent;
        else if (type == parent.type)
        {
            if (!scale)
                scale = parent.scale;
            if (!pto)
                pto = parent.pto;
            if (!first)
                first = parent.first;
            if (!last)
                last = parent.last;
            if (!duration)
                duration = parent.duration;
            if (!delta)
                delta = parent.delta;
            if (!parts)
                parts = parent.parts;
            if (!timeline)
                timeline = parent.timeline;
            if (!entries)
                entries = parent.entries;
            if (media.empty())
                media = parent.media;
            if (xml.empty())
                xml = parent.xml;
            if (!has_init)
                init = parent.init;
            if (!index.range)
                index = parent.index;
            if (!availability.offset)
                availability.offset = parent.availability.offset;
            if (!availability.complete)
                availability.complete = parent.availability.complete;
        }
    }
};

// Only these four scopes survive their closing tag. No XML DOM or copy of
// the document is needed. A timeline inherited by many renditions is shared.
struct Scope
{
    std::string id, xml, type, mime, codec, language, label;
    std::uint32_t width = 0, height = 0, rate = 0, channels = 0, fps = 0, divisor = 1;
    Time bandwidth = 0;
    bool main = false, commentary = false, encrypted = false, valid = true;
    bool description = false, hearing_impaired = false, forced = false;
    Optional start, duration, last, independent_cadence;
    Service service;
    Spec spec;
    std::vector<Base> bases;
    std::vector<Scope> children;

    void read(Attributes a)
    {
        id = a["id"];
        xml = a[xml_base];
        type = a["contentType"];
        mime = Lower(a["mimeType"].substr(0, a["mimeType"].find(';')));
        if (type.empty())
            type = a["mimeType"].substr(0, a["mimeType"].find('/'));
        codec = a["codecs"];
        language = Lower(a["lang"].empty() ? a[xml_lang] : a["lang"]);
        Integer(a["width"], width);
        Integer(a["height"], height);
        Integer(a["audioSamplingRate"], rate);
        if (!a["bandwidth"].empty() && (!Integer(a["bandwidth"], bandwidth) || bandwidth < 0))
            valid = false;
        const auto frame = a["frameRate"];
        const auto slash = frame.find('/');
        if (!Integer(frame.substr(0, slash), fps) ||
            (slash != frame.npos && (!Integer(frame.substr(slash + 1), divisor) || !divisor)))
        {
            fps = 0;
            divisor = 1;
        }
    }

    void inherit(const Scope &parent)
    {
        if (type.empty())
            type = parent.type;
        if (mime.empty())
            mime = parent.mime;
        if (codec.empty())
            codec = parent.codec;
        if (language.empty())
            language = parent.language;
        if (label.empty())
            label = parent.label;
        if (!width)
            width = parent.width;
        if (!height)
            height = parent.height;
        if (!rate)
            rate = parent.rate;
        if (!channels)
            channels = parent.channels;
        if (!fps)
        {
            fps = parent.fps;
            divisor = parent.divisor;
        }
        if (!last)
            last = parent.last;
        if (!independent_cadence)
            independent_cadence = parent.independent_cadence;
        main |= parent.main;
        commentary |= parent.commentary;
        description |= parent.description;
        hearing_impaired |= parent.hearing_impaired;
        forced |= parent.forced;
        encrypted |= parent.encrypted;
        valid &= parent.valid;
        spec.inherit(parent.spec);
    }
};

enum class Tag
{
    skip,
    mpd,
    period,
    adaptation,
    representation,
    base,
    label,
    location,
    service,
    spec,
    timeline,
    pattern
};

struct Reader
{
    XML_Parser parser = nullptr;
    Manifest document;
    Scope root;
    Scope *scope = &root;
    std::array<Scope *, 4> ancestors{};
    std::array<Tag, 48> tags{};
    unsigned depth = 0, level = 0, elements = 0, representations = 0, groups = 0, rows = 0;
    std::vector<Row> *pattern = nullptr;
    std::string text;
    std::vector<std::string> location_bases;
    Service service;
    bool scoped_service = false;
    const char *error = nullptr;

    void fail(const char *reason)
    {
        error = reason;
        XML_StopParser(parser, XML_FALSE);
    }

    void address(View tag, Attributes a)
    {
        auto &s = scope->spec;
        if (s.type != Spec::none)
            scope->valid = false;
        s.type = tag == "SegmentTemplate" ? Spec::templ
                 : tag == "SegmentList"   ? Spec::list
                                          : Spec::base;
        s.media = a["media"];
        s.xml = a[xml_base];
        s.init.url = a["initialization"];
        s.has_init = !s.init.url.empty();
        if (!Number(a["timescale"], s.scale, 1) || s.scale.value_or(1) > UINT32_MAX ||
            !Number(a["k"], s.parts, 1) || s.parts.value_or(1) > max_subsegments ||
            !Number(a["presentationTimeOffset"], s.pto) || !Number(a["duration"], s.duration, 1) ||
            !Number(a["startNumber"], s.first) || !Number(a["endNumber"], s.last) ||
            !Number(a["eptDelta"], s.delta, -maximum) || !s.availability.parse(a) ||
            !ByteRange(a["indexRange"], s.index.range) || !a["index"].empty() ||
            (!a["duration"].empty() && s.type == Spec::base))
            scope->valid = false;
    }

    void row(Attributes a, bool part)
    {
        if (++rows > max_rows)
            return fail("DASH timeline limit exceeded");
        Row row;
        const auto duration = a["d"];
        if (duration.empty() && !part)
            row.pattern = a["p"];
        if ((!duration.empty() && (!Integer(duration, row.duration) || row.duration <= 0)) ||
            (duration.empty() && row.pattern.empty()) || (!duration.empty() && !a["p"].empty()) ||
            (!a["r"].empty() && (!Integer(a["r"], row.repeat) || row.repeat < -1)) ||
            (!a["t"].empty() && (!Integer(a["t"], row.start) || row.start < 0)) ||
            (!a["pE"].empty() &&
             (!Integer(a["pE"], row.entry) || row.entry < 0 || row.pattern.empty())) ||
            (!a["k"].empty() &&
             (part || !Integer(a["k"], row.parts) || !row.parts || row.parts > max_subsegments)) ||
            !a["n"].empty() || !a["rpt"].empty() || (part && (row.repeat < 0 || row.start >= 0)))
            scope->valid = false;
        if (part)
        {
            if (pattern)
                pattern->push_back(std::move(row));
        }
        else
        {
            scope->spec.timeline->has_parts |= row.parts != 0;
            scope->spec.timeline->rows.push_back(std::move(row));
        }
    }

    Tag begin(Tag parent, View name, Attributes a)
    {
        if (depth == 1)
        {
            if (name != "MPD")
            {
                fail("Expected a DASH MPD");
                return Tag::skip;
            }
            root.read(a);
            document.dynamic = a["type"] == "dynamic";
            document.duration_us = Duration(a["mediaPresentationDuration"]);
            document.window_us = Duration(a["timeShiftBufferDepth"]);
            document.update_us = Duration(a["minimumUpdatePeriod"]);
            document.delay_us = Duration(a["suggestedPresentationDelay"]);
            document.min_buffer_us = Duration(a["minBufferTime"]);
            document.publish_us = Timestamp(a["publishTime"]);
            document.availability_start_us = Timestamp(a["availabilityStartTime"]);
            if ((!a["type"].empty() && a["type"] != "static" && !document.dynamic) ||
                (!a["publishTime"].empty() && !document.publish_us) ||
                (!a["availabilityStartTime"].empty() && !document.availability_start_us) ||
                (!a["mediaPresentationDuration"].empty() && !document.duration_us))
                fail("Invalid DASH presentation timing");
            return Tag::mpd;
        }
        const bool period = parent == Tag::mpd && name == "Period";
        const bool adaptation = parent == Tag::period && name == "AdaptationSet";
        const bool representation = parent == Tag::adaptation && name == "Representation";
        if (period || adaptation || representation)
        {
            if ((period && scope->children.size() >= 256) ||
                (adaptation && (scope->children.size() >= 512 || ++groups > 4096)) ||
                (representation && ++representations > 4096))
            {
                fail("DASH track limit exceeded");
                return Tag::skip;
            }
            ancestors[level++] = scope;
            scope = &scope->children.emplace_back();
            scope->read(a);
            if (period)
            {
                scope->start = Duration(a["start"]);
                scope->duration = Duration(a["duration"]);
                if ((!a["start"].empty() && !scope->start) ||
                    (!a["duration"].empty() && !scope->duration))
                    fail("Invalid DASH Period timing");
            }
            return period ? Tag::period : adaptation ? Tag::adaptation : Tag::representation;
        }
        if (parent == Tag::mpd || parent == Tag::period || parent == Tag::adaptation ||
            parent == Tag::representation)
        {
            if (name == "BaseURL")
            {
                if (scope->bases.size() >= 16)
                    return Tag::skip;
                auto &base = scope->bases.emplace_back();
                base.xml = a[xml_base];
                base.valid = base.availability.parse(a);
                return Tag::base;
            }
            if (name == "Location" && parent == Tag::mpd)
            {
                if (location_bases.size() == 16)
                    return Tag::skip;
                location_bases.emplace_back(a[xml_base]);
                return Tag::location;
            }
            if (name == "Label")
                return Tag::label;
            if (name == "ServiceDescription")
            {
                service = {};
                scoped_service = false;
                return Tag::service;
            }
            if (name == "SegmentTemplate" || name == "SegmentBase" || name == "SegmentList")
            {
                address(name, a);
                return Tag::spec;
            }
            if (name == "ContentProtection")
                scope->encrypted = true;
            if (name == "SegmentSequenceProperties")
            {
                unsigned cadence = 0;
                const auto sap = a["sapType"];
                // Unknown SAP types cannot authorize a mid-segment join.
                scope->independent_cadence = (sap.empty() || sap == "1" || sap == "2") &&
                                                     Integer(a["cadence"], cadence) &&
                                                     cadence <= max_subsegments
                                                 ? cadence
                                                 : 0;
            }
            if (name == "Role")
            {
                scope->main |= a["value"] == "main";
                scope->commentary |= a["value"] == "commentary" || a["value"] == "description";
                scope->description |= a["value"] == "description";
                scope->hearing_impaired |= a["value"] == "enhanced-audio-intelligibility";
            }
            if (name == "Role" || name == "Accessibility")
            {
                const auto value = a["value"];
                scope->forced |=
                    value == "forced-subtitle" || value == "forced_subtitle" || value == "forced";
                scope->hearing_impaired |= value == "caption" || value == "captions";
            }
            if (name == "Accessibility" &&
                a["schemeIdUri"] == "urn:tva:metadata:cs:AudioPurposeCS:2007")
            {
                scope->description |= a["value"] == "1";
                scope->hearing_impaired |= a["value"] == "2";
            }
            if (name == "AudioChannelConfiguration")
                Integer(a["value"], scope->channels);
            if (name == "SupplementalProperty" &&
                a["schemeIdUri"] == "http://dashif.org/guidelines/last-segment-number")
                scope->valid &= Number(a["value"], scope->last);
        }
        else if (parent == Tag::spec)
        {
            auto &s = scope->spec;
            if (name == "SegmentTimeline")
            {
                if (s.timeline)
                    scope->valid = false;
                s.timeline = std::make_shared<Timeline>();
                return Tag::timeline;
            }
            if (name == "Initialization" || name == "RepresentationIndex" || name == "SegmentURL")
            {
                const bool media = name == "SegmentURL";
                Resource resource;
                resource.url = a[media ? "media" : "sourceURL"];
                resource.xml_base = a[xml_base];
                if (!ByteRange(a[media ? "mediaRange" : "range"], resource.range))
                    scope->valid = false;
                if (media)
                {
                    if (++rows > max_rows)
                        fail("Too many DASH list entries");
                    if (!s.entries)
                        s.entries = std::make_shared<std::vector<Resource>>();
                    if ((!resource.range && resource.url.empty()) || !a["indexRange"].empty() ||
                        !a["index"].empty())
                        scope->valid = false;
                    s.entries->push_back(std::move(resource));
                }
                else if (name == "Initialization")
                {
                    s.init = std::move(resource);
                    s.has_init = true;
                }
                else
                    s.index = std::move(resource);
            }
        }
        else if (parent == Tag::timeline)
        {
            if (name == "S")
                row(a, false);
            else if (name == "Pattern")
            {
                auto &patterns = scope->spec.timeline->patterns;
                const auto id = a["id"];
                auto [it, inserted] = patterns.try_emplace(std::string(id));
                if (!inserted || id.empty())
                    scope->valid = false;
                pattern = &it->second;
                return Tag::pattern;
            }
            else
                scope->valid = false;
        }
        else if (parent == Tag::pattern && name == "P")
            row(a, true);
        else if (parent == Tag::service)
        {
            if (name == "Scope")
                scoped_service = true;
            if (name == "Latency")
            {
                service.target_us = Decimal(a["target"], 1000);
                service.min_us = Decimal(a["min"], 1000);
                service.max_us = Decimal(a["max"], 1000);
            }
            if (name == "PlaybackRate")
            {
                if (auto n = Decimal(a["min"], second); n && *n > 0)
                    service.min_rate = static_cast<double>(*n) / second;
                if (auto n = Decimal(a["max"], second); n && *n > 0)
                    service.max_rate = static_cast<double>(*n) / second;
            }
        }
        return Tag::skip;
    }

    static void start(void *context, const char *raw, const char **attrs)
    {
        auto &r = *static_cast<Reader *>(context);
        if (r.depth == r.tags.size() || ++r.elements > 150000)
            return r.fail("DASH XML limit exceeded");
        const auto parent = r.depth ? r.tags[r.depth - 1] : Tag::mpd;
        const auto slot = r.depth++;
        r.tags[slot] = Tag::skip;
        if (parent == Tag::skip)
            return;
        View name(raw);
        if (name.starts_with(dash_namespace))
            name.remove_prefix(dash_namespace.size());
        else if (name.find('|') != name.npos)
        {
            if (!slot)
                r.fail("Unknown DASH namespace");
            return;
        }
        for (unsigned i = 0; attrs[i]; i += 2)
            if (i >= 128 || View(attrs[i + 1]).size() > http::kMaxUrlBytes)
                return r.fail("DASH attribute limit exceeded");
        const auto tag = r.begin(parent, name, {attrs});
        if (tag == Tag::base || tag == Tag::label || tag == Tag::location)
            r.text.clear();
        r.tags[slot] = tag;
    }

    static void characters(void *context, const char *data, int count)
    {
        auto &r = *static_cast<Reader *>(context);
        if (r.depth == 0)
            return;
        const auto tag = r.tags[r.depth - 1];
        if (tag == Tag::base || tag == Tag::label || tag == Tag::location)
        {
            if (r.text.size() + count > http::kMaxUrlBytes)
                return r.fail("DASH text limit exceeded");
            r.text.append(data, count);
        }
    }

    static void finish(void *context, const char *)
    {
        auto &r = *static_cast<Reader *>(context);
        const auto tag = r.tags[--r.depth];
        if (tag == Tag::base)
            r.scope->bases.back().path = Trim(r.text);
        else if (tag == Tag::label && r.scope->label.empty())
            r.scope->label = Trim(r.text);
        else if (tag == Tag::location && r.document.locations.size() < 16)
            r.document.locations.emplace_back(Trim(r.text));
        else if (tag == Tag::service && !r.scoped_service && r.service.target_us &&
                 *r.service.target_us > 0 && !r.scope->service.target_us)
            r.scope->service = r.service;
        else if (tag == Tag::pattern)
            r.pattern = nullptr;
        else if (tag == Tag::period || tag == Tag::adaptation || tag == Tag::representation)
            r.scope = r.ancestors[--r.level];
    }

    bool read(View input)
    {
        parser = XML_ParserCreateNS(nullptr, '|');
        if (!parser)
            return false;
        XML_SetUserData(parser, this);
        XML_SetElementHandler(parser, start, finish);
        XML_SetCharacterDataHandler(parser, characters);
        XML_SetStartDoctypeDeclHandler(
            parser, [](void *self, const char *, const char *, const char *, int)
            { static_cast<Reader *>(self)->fail("DASH forbids document types"); });
        XML_SetParamEntityParsing(parser, XML_PARAM_ENTITY_PARSING_NEVER);
        const auto result =
            XML_Parse(parser, input.data(), static_cast<int>(input.size()), XML_TRUE);
        XML_ParserFree(parser);
        return result == XML_STATUS_OK && !error;
    }
};

using Routes = std::vector<Route>;

Routes Bases(const Scope &scope, const Routes &parents)
{
    Routes routes;
    for (const auto &parent : parents)
    {
        Route inherited = parent;
        if (!scope.xml.empty())
            inherited.base = Resolve(parent.base, scope.xml);
        if (inherited.base.empty())
            continue;
        if (scope.bases.empty())
            routes.push_back(std::move(inherited));
        for (const auto &base : scope.bases)
        {
            if (routes.size() == 16)
                return routes;
            Route route = inherited;
            if (!base.valid || !base.availability.apply(route))
                continue;
            if (!base.xml.empty())
                route.base = Resolve(route.base, base.xml);
            if (!route.base.empty())
                route.base = Resolve(route.base, base.path);
            if (!route.base.empty())
                routes.push_back(std::move(route));
        }
    }
    return routes;
}

bool Append(std::vector<Run> &grid, Time tick, Time duration, Time number, Time count,
            unsigned parts = 0)
{
    if (tick < 0 || duration < 1 || number < 0 || count <= 0 ||
        Wide(tick) + Wide(count) * duration > maximum || Wide(number) + count - 1 > maximum)
        return false;
    if (!grid.empty())
    {
        auto &previous = grid.back();
        if (previous.duration == duration && previous.parts == parts &&
            previous.tick + previous.duration * previous.count == tick)
        {
            previous.count += count;
            return true;
        }
    }
    if (grid.size() == max_rows)
        return false;
    grid.push_back({tick, duration, count, number, true, parts});
    return true;
}

// Emit groups of equal durations, including rotated Pattern entries, without
// iterating once per segment in large constant-duration patterns.
bool Pattern(const Timeline &timeline, const Row &row, Time &tick, Time &number, Time count,
             std::vector<Run> &grid, std::size_t &budget)
{
    const auto found = timeline.patterns.find(row.pattern);
    if (found == timeline.patterns.end() || found->second.empty())
        return false;
    const auto &parts = found->second;
    if (parts.size() > budget)
        return false;
    budget -= parts.size();
    Time length = 0;
    bool uniform = true;
    for (const auto &part : parts)
    {
        if (part.repeat >= maximum - length || !part.duration)
            return false;
        length += 1 + part.repeat;
        uniform &= part.duration == parts.front().duration;
    }
    auto offset = row.entry % length;
    while (count > 0)
    {
        for (const auto &part : parts)
        {
            if (offset > part.repeat)
            {
                offset -= part.repeat + 1;
                continue;
            }
            const auto n = uniform ? count : std::min(count, part.repeat + 1 - offset);
            if (!budget)
                return false;
            --budget;
            if (!Append(grid, tick, part.duration, number, n, row.parts) || n > maximum - number)
                return false;
            tick += n * part.duration;
            number += n;
            count -= n;
            if (count == 0)
                return true;
            offset = 0;
        }
    }
    return true;
}

bool BuildGrid(const Spec &s, const Track &track, std::vector<Run> &grid, std::size_t &budget)
{
    const Wide max_count = s.last ? Wide(*s.last) - track.first_number + 1 : maximum;
    if (max_count <= 0)
        return false;
    Wide remaining = max_count;
    if (s.entries)
        remaining = std::min(remaining, Wide(s.entries->size()));
    if (!s.timeline)
    {
        if (!s.duration || *s.duration <= 0)
            return false;
        const Wide start = Wide(track.presentation_offset) +
                           Wide(track.first_number - track.number_origin) * *s.duration;
        if (start < 0 || start > maximum)
            return false;
        const auto count = std::min(
            {remaining, (maximum - start) / *s.duration, Wide(maximum - track.first_number)});
        return Append(grid, static_cast<Time>(start), *s.duration, track.first_number,
                      static_cast<Time>(count));
    }
    const auto &rows = s.timeline->rows;
    Time tick = 0, number = track.first_number;
    for (std::size_t i = 0; i < rows.size(); ++i)
    {
        if (budget == 0)
            return false;
        --budget;
        const auto &row = rows[i];
        if (row.start >= 0)
        {
            // Permit only a rounding overlap. Keep the new raw address and
            // clip the preceding coverage, never slide the whole timeline.
            if (i && row.start < tick &&
                ((rows[i - 1].repeat >= 0 && Wide(tick - row.start) * 1000 > track.timescale) ||
                 row.start <= grid.back().tick + (grid.back().count - 1) * grid.back().duration))
                return false;
            tick = row.start;
        }
        if (remaining == 0)
            return !s.entries && !grid.empty();
        Wide count = Wide(row.repeat) + 1;
        if (row.repeat < 0)
        {
            if (!row.pattern.empty() || !row.duration)
                return false;
            if (i + 1 < rows.size())
            {
                const auto until = rows[i + 1].start;
                if (until <= tick)
                    return false;
                count = 1 + (until - tick - 1) / row.duration;
            }
            else
                count = std::min(
                    {remaining, Wide((maximum - tick) / row.duration), Wide(maximum - number)});
        }
        if (s.entries && count > remaining)
            return false;
        count = std::min(remaining, count);
        if (count <= 0 || count > maximum - number)
            return false;
        const auto n = static_cast<Time>(count);
        if (row.pattern.empty())
        {
            if (!Append(grid, tick, row.duration, number, n, row.parts))
                return false;
            tick += n * row.duration;
            number += n;
        }
        else
        {
            if (!Pattern(*s.timeline, row, tick, number, n, grid, budget))
                return false;
        }
        remaining -= n;
    }
    return !grid.empty() &&
           (!s.entries || number - track.first_number == static_cast<Time>(s.entries->size()));
}

const Track *Previous(const Manifest *previous, const Period &period, const Track &track)
{
    if (previous)
        for (const auto &prior : previous->periods)
            if (prior.id == period.id && prior.start_us == period.start_us)
                for (const auto &t : prior.tracks)
                    if (t.kind == track.kind && t.adaptation_id == track.adaptation_id &&
                        t.id == track.id && t.timescale == track.timescale &&
                        t.media == track.media &&
                        t.presentation_offset == track.presentation_offset)
                        return &t;
    return nullptr;
}

struct Resolver
{
    using Key = std::tuple<const Timeline *, Time, Time, Time, Time>;
    std::map<Key, std::shared_ptr<const std::vector<Run>>> grids;
    std::size_t budget = 4 * max_rows;
    std::size_t metadata = 32 * 1024 * 1024;
    const Manifest *previous = nullptr;

    bool add(Period &period, const Scope &group, Scope &rep, const Routes &parents, bool live,
             unsigned group_index)
    {
        auto &s = rep.spec;
        if (!rep.valid)
            return false;
        Track track;
        const auto codec = Lower(rep.codec);
        if (rep.mime == "text/vtt" && (codec.empty() || codec == "wvtt" || codec == "webvtt"))
            track.kind = Kind::webvtt;
        else if (codec == "wvtt")
            track.kind = Kind::mp4_webvtt;
        else if (rep.mime == "application/ttml+xml" || rep.mime == "application/ttml" ||
                 rep.mime == "text/ttml" || rep.mime == "application/dfxp+xml" ||
                 (codec == "ttml" && rep.mime != "application/mp4"))
            track.kind = Kind::ttml;
        else if (codec == "stpp" || codec.starts_with("stpp.") || codec == "dfxp" ||
                 (codec == "ttml" && rep.mime == "application/mp4"))
            track.kind = Kind::mp4_ttml;
        else if (rep.type == "audio" || codec.starts_with("mp4a") || codec == "ac-3" ||
                 codec == "ec-3")
            track.kind = Kind::audio;
        else if (rep.type != "video" && !codec.starts_with("avc") && !codec.starts_with("hvc") &&
                 !codec.starts_with("hev"))
            return false;
        const bool single = track.subtitle() &&
                            (s.type == Spec::none || (s.type == Spec::base && !s.index.range)) &&
                            (!rep.bases.empty() || !group.bases.empty());
        if (!single && s.type == Spec::none)
            return false;
        track.id = rep.id;
        track.adaptation_id = group.id;
        track.codec = codec;
        track.bandwidth = rep.bandwidth;
        track.width = rep.width;
        track.height = rep.height;
        track.sample_rate = rep.rate;
        track.channels = rep.channels;
        track.rate_numerator = rep.fps;
        track.rate_denominator = rep.divisor;
        track.language = rep.language;
        track.label = rep.label;
        track.main = rep.main;
        track.commentary = rep.commentary || rep.description;
        track.description = rep.description;
        track.hearing_impaired = rep.hearing_impaired;
        track.forced = rep.forced;
        track.adaptation_index = group_index;
        track.protected_content = rep.encrypted;
        track.period_start_us = period.start_us;
        track.period_end_us = period.end_us;
        track.timescale = s.scale.value_or(1);
        track.presentation_offset = s.pto.value_or(0);
        track.first_number = s.first.value_or(1);
        track.number_origin = track.first_number;
        track.delta = s.delta.value_or(0);
        if (rep.last && (!s.last || *rep.last < *s.last))
            s.last = rep.last;
        if (s.last && *s.last < track.first_number)
            return false;
        for (auto route : Bases(rep, parents))
        {
            if (!s.xml.empty())
                route.base = Resolve(route.base, s.xml);
            if (!route.base.empty() && s.availability.apply(route))
                track.routes.push_back(std::move(route));
        }
        if (track.routes.empty())
            return false;
        // Shared attributes and long BaseURL alternatives can otherwise
        // multiply the input size by the number of Representations.
        std::size_t weight = track.label.size() + track.language.size() + track.id.size() +
                             track.adaptation_id.size() + track.codec.size() + s.media.size() +
                             s.init.url.size() + s.init.xml_base.size() + s.xml.size();
        for (const auto &route : track.routes)
            weight += route.base.size();
        if (weight > metadata)
        {
            budget = 0;
            return false;
        }
        metadata -= weight;
        if (single)
        {
            track.address = Address::single;
            period.tracks.push_back(std::move(track));
            return true;
        }
        track.initialization = s.init;
        if (s.type == Spec::templ)
        {
            if (s.entries || s.index.range)
                return false;
            track.media = s.media;
            track.address = s.timeline ? Address::timeline : Address::numbered;
            bool subnumbers = false;
            const Segment probe{};
            if (track.media.find("$SubNumber") != std::string::npos &&
                Expand(track.media, track, &probe, &subnumbers).empty())
                return false;
            if (subnumbers)
            {
                if (!s.parts && (!s.timeline || !s.timeline->has_parts))
                    return false;
                track.default_parts = static_cast<unsigned>(s.parts.value_or(1));
                track.independent_cadence =
                    static_cast<unsigned>(rep.independent_cadence.value_or(0));
            }
            if (!s.init.url.empty())
            {
                track.initialization.url = Expand(s.init.url, track, nullptr);
                if (track.initialization.url.empty())
                    return false;
            }
            if (track.address == Address::numbered)
            {
                if (!live)
                    track.template_offset = track.presentation_offset;
                if (auto *prior = Previous(previous, period, track);
                    prior && prior->address == Address::numbered && s.duration && prior->runs &&
                    prior->runs->front().duration == *s.duration)
                    track.number_origin = prior->number_origin;
            }
        }
        else if (s.type == Spec::list)
        {
            if (!s.entries || s.entries->empty() || s.index.range || !s.media.empty())
                return false;
            track.address = Address::list;
            track.entries = s.entries;
            track.number_origin = 1;
            if (!s.duration && !s.timeline && s.entries->size() == 1 && period.end_us)
            {
                const Wide duration = Wide(*period.end_us - period.start_us) * track.timescale;
                if (duration / second > maximum)
                    return false;
                s.duration = static_cast<Time>((duration + second - 1) / second);
            }
        }
        else
        {
            if (!s.index.range || s.entries || s.timeline ||
                s.index.range->last - s.index.range->first >= static_cast<Time>(max_index_bytes))
                return false;
            track.address = Address::base;
            track.index = s.index;
            period.tracks.push_back(std::move(track));
            return true;
        }
        std::shared_ptr<const std::vector<Run>> *cached = nullptr;
        if (s.timeline && !s.entries)
            cached = &grids[{s.timeline.get(), track.first_number, s.last.value_or(-1),
                             track.timescale, track.presentation_offset}];
        if (cached && *cached)
            track.runs = *cached;
        else
        {
            auto grid = std::make_shared<std::vector<Run>>();
            if (!BuildGrid(s, track, *grid, budget))
                return false;
            track.runs = grid;
            if (cached)
                *cached = grid;
        }
        track.open_ended =
            !s.entries && !s.last && (!s.timeline || s.timeline->rows.back().repeat < 0);
        const auto first = track.next(period.start_us, maximum);
        if (!first || track.segment(*first).url.empty() || track.init().url.empty())
            return false;
        period.tracks.push_back(std::move(track));
        return true;
    }
};

bool ResolvePeriods(Reader &reader, View url, const Manifest *previous)
{
    auto &doc = reader.document;
    doc.service = reader.root.service;
    auto &scopes = reader.root.children;
    if (scopes.empty() || (previous && previous->publish_us && doc.publish_us &&
                           *doc.publish_us < *previous->publish_us))
        return false;
    if (!scopes.front().start)
        scopes.front().start = 0;
    for (std::size_t i = 1; i < scopes.size(); ++i)
    {
        auto &before = scopes[i - 1];
        if (!scopes[i].start && before.start && before.duration)
        {
            if (*before.duration > maximum - *before.start)
                return false;
            scopes[i].start = *before.start + *before.duration;
        }
        if (scopes[i].start && before.start && *scopes[i].start < *before.start)
            return false;
    }
    const auto mpd_base = Resolve(url, reader.root.xml);
    for (std::size_t i = 0; i < doc.locations.size(); ++i)
    {
        const auto base = Resolve(mpd_base, reader.location_bases[i]);
        auto &location = doc.locations[i];
        if (!location.empty())
            location = base.empty() ? std::string{} : Resolve(base, location);
    }
    std::erase(doc.locations, std::string{});
    const auto roots = Bases(reader.root, {{std::string(url)}});
    Resolver resolver;
    resolver.previous = previous;
    for (std::size_t i = 0; i < scopes.size(); ++i)
    {
        auto &scope = scopes[i];
        if (!scope.start || scope.duration == 0)
            continue;
        Period period;
        period.id = scope.id;
        period.start_us = *scope.start;
        period.end_us = i + 1 < scopes.size() ? scopes[i + 1].start : doc.duration_us;
        if (scope.duration)
        {
            if (*scope.duration > maximum - period.start_us)
                return false;
            period.end_us =
                std::min(period.end_us.value_or(maximum), period.start_us + *scope.duration);
        }
        if (period.end_us && *period.end_us <= period.start_us)
            continue;
        period.service = scope.service;
        scope.inherit(reader.root);
        const auto routes = Bases(scope, roots);
        for (auto &group : scope.children)
        {
            group.inherit(scope);
            const auto alternatives = Bases(group, routes);
            for (auto &rep : group.children)
            {
                rep.inherit(group);
                resolver.add(period, group, rep, alternatives, doc.dynamic,
                             &group - scope.children.data());
                if (resolver.budget == 0)
                    return false;
            }
        }
        if (std::none_of(period.tracks.begin(), period.tracks.end(),
                         [](const auto &track) { return !track.subtitle(); }))
            continue;
        if (!period.end_us && !doc.dynamic)
        {
            Time last = 0;
            for (const auto &track : period.tracks)
                if (const auto end = track.end(); !track.subtitle() && end)
                    last = std::max(last, *end);
            if (last > period.start_us)
            {
                period.end_us = last;
                for (auto &track : period.tracks)
                    track.period_end_us = last;
            }
        }
        doc.periods.push_back(std::move(period));
    }
    return !doc.periods.empty();
}
} // namespace

bool Parse(std::string_view xml, std::string_view url, Manifest &out, std::string &error,
           const Manifest *previous)
{
    error.clear();
    if (xml.empty() || xml.size() > max_manifest_bytes || url.size() > http::kMaxUrlBytes ||
        url.find('\0') != url.npos || !http::IsSupportedPlaylistUrl(std::string(url).c_str()))
    {
        error = "Invalid DASH document size or URL.";
        return false;
    }
    Reader reader;
    if (!reader.read(xml))
    {
        error = reader.error ? reader.error : "Malformed DASH XML.";
        return false;
    }
    if (!ResolvePeriods(reader, url, previous))
    {
        error = "Stale DASH manifest or no addressable audio/video tracks.";
        return false;
    }
    out = std::move(reader.document);
    return true;
}

bool IsManifestUrl(std::string_view url)
{
    url = url.substr(0, url.find_first_of("?#"));
    return url.size() >= 4 && Lower(url.substr(url.size() - 4)) == ".mpd";
}
} // namespace iptv::dash
