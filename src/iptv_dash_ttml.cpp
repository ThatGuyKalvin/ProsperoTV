// ProsperoTV - TTML and IMSC captions on the DASH presentation timeline.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "iptv_dash_ttml.h"
#include "iptv_dash_internal.h"

#include <expat.h>
#include <png.h>
#include <zlib.h>
extern "C"
{
#include <libavutil/base64.h>
}
#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <map>

namespace iptv::dash
{
namespace
{
using View = std::string_view;
using Bytes = std::vector<std::uint8_t>;
constexpr auto max_text = 8192u;
constexpr auto max_cues = 8192u;
constexpr View spaces = " \r\t\n";

View Trim(View value)
{
    const auto start = value.find_first_not_of(spaces);
    if (start == value.npos)
        return {};
    return value.substr(start, value.find_last_not_of(spaces) - start + 1);
}

View Word(View &value)
{
    value = Trim(value);
    const auto word = value.substr(0, value.find_first_of(spaces));
    value = Trim(value.substr(word.size()));
    return word;
}

View Local(View name)
{
    return name.substr(name.rfind('|') + 1);
}

struct Attributes
{
    const char **data;
    View operator[](View key) const
    {
        for (auto a = data; *a; a += 2)
            if (Local(a[0]) == key)
                return Trim(a[1]);
        return {};
    }
};

// Use rational arithmetic through conversion to microseconds. Rounding a
// fractional frame rate to an integer visibly drifts over a long programme.
bool Scaled(View text, Wide numerator, Wide denominator, Time &value)
{
    const auto dot = text.find('.');
    Time integral = 0;
    if (!Integer(text.substr(0, dot), integral) || integral < 0 || integral > 1000000000000000LL)
        return false;
    Wide scaled = integral;
    if (dot != text.npos)
    {
        const auto fraction = text.substr(dot + 1);
        if (fraction.empty() || fraction.find_first_not_of("0123456789") != View::npos)
            return false;
        for (auto c : fraction.substr(0, 9))
        {
            scaled = scaled * 10 + (c - '0');
            denominator *= 10;
        }
    }
    const auto result = scaled * numerator / denominator;
    if (result > maximum)
        return false;
    value = static_cast<Time>(result);
    return true;
}

struct Rate
{
    unsigned frames = 30, subframes = 1, multiplier = 1, divisor = 1, ticks = 0;

    bool set(Attributes a)
    {
        const auto base = a["timeBase"];
        if (!base.empty() && base != "media")
            return false;
        const auto positive = [](View v, unsigned &number)
        { return Integer(v, number) && number && number <= 1000000; };
        if (!a["frameRate"].empty() && !positive(a["frameRate"], frames))
            return false;
        if (!a["subFrameRate"].empty() && !positive(a["subFrameRate"], subframes))
            return false;
        auto pair = a["frameRateMultiplier"];
        if (!pair.empty() && (!positive(Word(pair), multiplier) || !positive(pair, divisor)))
            return false;
        if (!a["tickRate"].empty())
        {
            if (!Integer(a["tickRate"], ticks) || !ticks)
                return false;
        }
        else if (a["frameRate"].empty())
            ticks = 1;
        return true;
    }

    bool parse(View v, Time &out) const
    {
        const Wide frame_count = Wide(frames) * multiplier;
        const Wide frame_us = Wide(second) * divisor;
        if (v.find(':') == v.npos)
        {
            if (v == "0")
            {
                out = 0;
                return true;
            }
            if (v.ends_with("ms"))
                return Scaled(v.substr(0, v.size() - 2), 1000, 1, out);
            if (v.empty())
                return false;
            const auto n = v.substr(0, v.size() - 1);
            switch (v.back())
            {
            case 'h':
                return Scaled(n, 3600 * second, 1, out);
            case 'm':
                return Scaled(n, 60 * second, 1, out);
            case 's':
                return Scaled(n, second, 1, out);
            case 'f':
                return Scaled(n, frame_us, frame_count, out);
            case 't':
                return ticks ? Scaled(n, second, ticks, out)
                             : Scaled(n, frame_us, frame_count * subframes, out);
            default:
                return false;
            }
        }
        const auto colon = v.find(':');
        unsigned hours, minutes;
        if (colon < 2 || v.size() < colon + 6 || v[colon + 3] != ':' ||
            !Integer(v.substr(0, colon), hours) || !Integer(v.substr(colon + 1, 2), minutes) ||
            minutes >= 60)
            return false;
        v.remove_prefix(colon + 4);
        const auto sep = v.find(':');
        const auto seconds = v.substr(0, sep);
        Time sec;
        if (seconds.substr(0, seconds.find('.')).size() != 2 || !Scaled(seconds, second, 1, sec) ||
            sec >= 60 * second)
            return false;
        Wide value = (Wide(hours) * 3600 + minutes * 60) * second + sec;
        if (sep != v.npos)
        {
            if (sep != 2)
                return false;
            v.remove_prefix(sep + 1);
            const auto dot = v.find('.');
            unsigned frame, sub = 0;
            if (!Integer(v.substr(0, dot), frame) || frame >= frames ||
                (dot != v.npos && (!Integer(v.substr(dot + 1), sub) || sub >= subframes)))
                return false;
            value += (Wide(frame) * subframes + sub) * frame_us / (frame_count * subframes);
        }
        if (value > maximum)
            return false;
        out = static_cast<Time>(value);
        return true;
    }
};

struct Layout
{
    unsigned x = 0, y = 0, width = 0, height = 0;
    bool hidden = false;
};

struct Interval
{
    Time begin = 0, end = maximum;
};

enum class Tag
{
    skip,
    root,
    head,
    metadata,
    definition,
    body,
    div,
    paragraph,
    span,
    line,
    image
};

struct Node
{
    Tag tag = Tag::skip;
    Interval interval;
    Layout layout;
    Time cursor = 0;
    bool sequential = false, preserve = false;
};

struct Piece
{
    Interval interval;
    std::string text;
    bool preserve = false, line = false;
};

bool TTNamespace(View name)
{
    const auto sep = name.rfind('|');
    if (sep == name.npos)
        return true;
    const auto ns = name.substr(0, sep);
    return ns == "http://www.w3.org/ns/ttml" || ns == "http://www.w3.org/2006/10/ttaf1" ||
           ns == "http://www.w3.org/2006/04/ttaf1" || ns == "http://www.w3.org/2004/11/ttaf1";
}

bool Base64(View data, Bytes &bytes)
{
    std::string clean;
    clean.reserve(data.size());
    for (const auto c : data)
        if (spaces.find(c) == View::npos)
            clean += c;
    if (clean.empty() || clean.size() > 2 * 1024 * 1024)
        return false;
    bytes.resize(clean.size() / 4 * 3 + 3);
    const int count = av_base64_decode(bytes.data(), clean.c_str(), static_cast<int>(bytes.size()));
    if (count <= 0)
        return false;
    bytes.resize(count);
    return true;
}

// A document holds one active paragraph, named regions and bounded image
// references. Neither a DOM nor a copy of the entire MPD is needed.
struct Document
{
    TtmlInput &input;
    std::span<const TextBytes> images;
    XML_Parser parser = nullptr;
    std::array<Node, 48> nodes{};
    unsigned depth = 0, elements = 0;
    unsigned canvas_w = 1920, canvas_h = 1080, columns = 32, rows = 15;
    Rate rate;
    bool failed = false, body = false;
    std::map<std::string, Layout, std::less<>> regions, styles;
    std::map<std::string, std::shared_ptr<const Bytes>, std::less<>> embedded;
    std::string image_id, encoded;
    std::vector<Piece> pieces;
    std::vector<TextCue> cues;

    Document(TtmlInput &in, std::span<const TextBytes> imgs) : input(in), images(imgs)
    {
    }

    void fail()
    {
        failed = true;
        XML_StopParser(parser, XML_FALSE);
    }

    bool coordinate(View text, unsigned limit, unsigned cells, unsigned &result) const
    {
        Time value;
        if (text.ends_with('%'))
        {
            text.remove_suffix(1);
            if (!Scaled(text, limit, 100, value))
                return false;
        }
        else if (text.ends_with('c'))
        {
            text.remove_suffix(1);
            if (!Scaled(text, limit, cells, value))
                return false;
        }
        else
        {
            if (text.ends_with("px"))
                text.remove_suffix(2);
            if (!Scaled(text, 1, 1, value))
                return false;
        }
        if (value < 0 || value > 16384)
            return false;
        result = static_cast<unsigned>(value);
        return true;
    }

    void pair(View value, unsigned &x, unsigned &y) const
    {
        unsigned left, top;
        if (coordinate(Word(value), canvas_w, columns, left) &&
            coordinate(value, canvas_h, rows, top))
        {
            x = left;
            y = top;
        }
    }

    void layout(Attributes a, Layout &l) const
    {
        if (const auto it = regions.find(a["region"]); it != regions.end())
            l = it->second;
        auto refs = a["style"];
        while (!refs.empty())
        {
            const auto style = styles.find(Word(refs));
            if (style != styles.end())
            {
                const auto &value = style->second;
                if (value.width)
                {
                    l.width = value.width;
                    l.height = value.height;
                }
                if (value.x || value.y)
                {
                    l.x = value.x;
                    l.y = value.y;
                }
                l.hidden |= value.hidden;
            }
        }
        if (!a["origin"].empty())
            pair(a["origin"], l.x, l.y);
        if (!a["extent"].empty())
            pair(a["extent"], l.width, l.height);
        l.hidden |= a["display"] == "none" || a["visibility"] == "hidden" || a["opacity"] == "0" ||
                    a["ruby"] == "text" || a["ruby"] == "delimiter";
    }

    bool timing(const Node &parent, Attributes a, Node &node) const
    {
        const Time base = parent.sequential ? parent.cursor : parent.interval.begin;
        auto &range = node.interval;
        range = {base, parent.interval.end};
        const auto add = [&](View text, Time anchor, Time &out)
        {
            Time t;
            if (!rate.parse(text, t) || t > maximum - anchor)
                return false;
            out = anchor + t;
            return true;
        };
        if (!a["begin"].empty() && !add(a["begin"], base, range.begin))
            return false;
        if (!a["end"].empty() && a["end"] != "indefinite")
        {
            Time end;
            if (!add(a["end"], base, end))
                return false;
            range.end = std::min(range.end, end);
        }
        if (!a["dur"].empty() && a["dur"] != "indefinite")
        {
            Time end;
            if (!add(a["dur"], range.begin, end))
                return false;
            range.end = std::min(range.end, end);
        }
        node.sequential = a["timeContainer"] == "seq";
        node.cursor = range.begin;
        return true;
    }

    void emit(Interval when, std::string text, std::shared_ptr<const CaptionImage> image = {})
    {
        if (when.end <= when.begin || (!image && text.empty()))
            return;
        if (text.size() > max_text || cues.size() >= max_cues || text.size() > input.output_left)
            return fail();
        input.output_left -= text.size();
        cues.push_back({when.begin, when.end, std::move(text), std::move(image)});
    }

    void paragraph()
    {
        // A timed span changes the paragraph only at its two boundaries.
        std::vector<Time> cuts;
        std::size_t cost = 0;
        for (const auto &part : pieces)
        {
            cuts.push_back(part.interval.begin);
            cuts.push_back(part.interval.end);
            cost += part.text.size() + 1;
        }
        std::sort(cuts.begin(), cuts.end());
        cuts.erase(std::unique(cuts.begin(), cuts.end()), cuts.end());
        if (cost && cuts.size() > input.span_work_left / cost)
            return fail();
        input.span_work_left -= cuts.size() * cost;
        const auto first = cues.size();
        for (std::size_t i = 1; i < cuts.size(); ++i)
        {
            std::string text;
            bool space = false;
            for (const auto &part : pieces)
            {
                if (part.interval.begin > cuts[i - 1] || part.interval.end <= cuts[i - 1])
                    continue;
                if (part.line)
                {
                    text += '\n';
                    space = false;
                    continue;
                }
                for (char ch : part.text)
                {
                    if (!part.preserve && spaces.find(ch) != View::npos)
                    {
                        space = !text.empty() && text.back() != '\n';
                        continue;
                    }
                    if (space)
                        text += ' ';
                    space = false;
                    text += ch;
                    if (text.size() > max_text)
                        return fail();
                }
            }
            if (text.find_first_not_of(spaces) == std::string::npos)
                continue;
            if (cues.size() > first && cues.back().end_us == cuts[i - 1] &&
                cues.back().text == text)
                cues.back().end_us = cuts[i];
            else
                emit({cuts[i - 1], cuts[i]}, std::move(text));
            if (failed)
                return;
        }
        pieces.clear();
    }

    void picture(const Node &node, View source)
    {
        if (source.empty() || source == "none" || node.layout.hidden)
            return;
        if (source.starts_with("url(") && source.ends_with(')'))
            source = Trim(source.substr(4, source.size() - 5));
        if (source.size() >= 2 && (source.front() == '\'' || source.front() == '"') &&
            source.front() == source.back())
            source = source.substr(1, source.size() - 2);
        auto image = std::make_shared<CaptionImage>();
        image->canvas_width = canvas_w;
        image->canvas_height = canvas_h;
        image->x = node.layout.x;
        image->y = node.layout.y;
        image->width = node.layout.width;
        image->height = node.layout.height;
        if (source.starts_with('#'))
        {
            const auto it = embedded.find(source.substr(1));
            if (it == embedded.end())
                return fail();
            image->png = it->second;
        }
        else if (source.starts_with("data:image/png;base64,"))
        {
            auto data = std::make_shared<Bytes>();
            if (!Base64(source.substr(22), *data))
                return fail();
            image->png = std::move(data);
        }
        else if (source.starts_with("urn:mpeg:"))
        {
            const auto marker = source.rfind(":subs:");
            unsigned index;
            if (marker == View::npos || !Integer(source.substr(marker + 6), index) || !index ||
                index > images.size())
                return fail();
            const auto bytes = images[index - 1];
            const auto [item, added] = embedded.try_emplace(std::string(source));
            if (added)
                item->second = std::make_shared<Bytes>(bytes.begin(), bytes.end());
            image->png = item->second;
        }
        else
        {
            if (source.empty() || source.size() > http::kMaxUrlBytes)
                return fail();
            image->url = source;
        }
        emit(node.interval, {}, std::move(image));
    }

    void begin(View name, Attributes a)
    {
        if (depth == nodes.size() || ++elements > 65536)
            return fail();
        for (unsigned i = 0; a.data[i]; i += 2)
            if (i >= 128 || (View(a.data[i + 1]).size() > 4096 && Local(a.data[i]) != "src" &&
                             Local(a.data[i]) != "backgroundImage"))
                return fail();
        const auto tag = Local(name);
        Node &n = nodes[depth++];
        n = {};
        if (depth == 1)
        {
            if (tag != "tt" || !TTNamespace(name) || !rate.set(a))
                return fail();
            n.tag = Tag::root;
            n.preserve = a["space"] == "preserve";
            auto cells = a["cellResolution"];
            if (!cells.empty() &&
                (!Integer(Word(cells), columns) || !Integer(cells, rows) || !columns || !rows))
                return fail();
            if (!a["extent"].empty())
                pair(a["extent"], canvas_w, canvas_h);
            if (!canvas_w || !canvas_h)
                return fail();
            return;
        }
        const auto &parent = nodes[depth - 2];
        if (parent.tag == Tag::skip)
            return;
        if (tag == "metadata")
        {
            n.tag = Tag::metadata;
            return;
        }
        if (parent.tag == Tag::metadata)
        {
            if (tag == "image" && !a["id"].empty() &&
                (a["imagetype"] == "PNG" || a["type"] == "image/png") &&
                (a["encoding"] == "Base64" || a["encoding"] == "base64"))
            {
                n.tag = Tag::definition;
                image_id = a["id"];
                encoded.clear();
            }
            return;
        }
        if (!TTNamespace(name))
            return;
        if (tag == "head" && parent.tag == Tag::root)
        {
            n.tag = Tag::head;
            return;
        }
        if (parent.tag == Tag::head)
        {
            if (tag == "styling" || tag == "layout")
                n.tag = Tag::head;
            else if ((tag == "region" || tag == "style") && !a["id"].empty())
            {
                auto &table = tag == "region" ? regions : styles;
                if (table.size() >= 1024)
                    return fail();
                layout(a, n.layout);
                table[std::string(a["id"])] = n.layout;
            }
            return;
        }
        const bool inline_content = parent.tag == Tag::paragraph || parent.tag == Tag::span;
        if (tag == "body" && parent.tag == Tag::root)
        {
            n.tag = Tag::body;
            body = true;
        }
        else if (tag == "div" && (parent.tag == Tag::body || parent.tag == Tag::div))
            n.tag = Tag::div;
        else if (tag == "p" && (parent.tag == Tag::body || parent.tag == Tag::div))
            n.tag = Tag::paragraph;
        else if (tag == "span" && inline_content)
            n.tag = Tag::span;
        else if (tag == "br" && inline_content)
            n.tag = Tag::line;
        else if (tag == "image" &&
                 (parent.tag == Tag::body || parent.tag == Tag::div || inline_content))
            n.tag = Tag::image;
        else
            return;
        if (!timing(parent, a, n))
            return fail();
        n.preserve = a["space"].empty() ? parent.preserve : a["space"] == "preserve";
        n.layout = parent.layout;
        layout(a, n.layout);
        n.layout.hidden |= parent.layout.hidden || n.interval.end <= n.interval.begin;
        if (n.layout.hidden)
            return;
        if (n.tag == Tag::line)
            pieces.push_back({n.interval, {}, false, true});
        if (n.tag == Tag::image)
            picture(n, a["src"]);
        else if (!a["backgroundImage"].empty())
            picture(n, a["backgroundImage"]);
    }

    void characters(View text)
    {
        if (!depth)
            return;
        const auto &n = nodes[depth - 1];
        if (n.tag == Tag::definition)
        {
            encoded.append(text);
            return;
        }
        if ((n.tag != Tag::paragraph && n.tag != Tag::span) || n.layout.hidden)
            return;
        if (pieces.size() > 4096)
            return fail();
        if (pieces.empty() || pieces.back().line || pieces.back().preserve != n.preserve ||
            pieces.back().interval.begin != n.interval.begin ||
            pieces.back().interval.end != n.interval.end)
            pieces.push_back({n.interval, {}, n.preserve, false});
        auto &data = pieces.back().text;
        if (data.size() + text.size() > max_text)
            return fail();
        data.append(text);
    }

    void finish()
    {
        if (failed || !depth)
            return;
        const auto &n = nodes[--depth];
        if (n.tag == Tag::definition)
        {
            auto png = std::make_shared<Bytes>();
            if (embedded.size() >= 1024 || !Base64(encoded, *png))
                return fail();
            embedded[image_id] = std::move(png);
        }
        if (n.tag == Tag::paragraph)
            paragraph();
        if (depth && nodes[depth - 1].sequential && n.tag >= Tag::body)
            nodes[depth - 1].cursor = n.interval.end;
    }

    bool read(TextBytes xml)
    {
        parser = XML_ParserCreateNS(nullptr, '|');
        if (!parser)
            return false;
        XML_SetUserData(parser, this);
        XML_SetElementHandler(
            parser, [](void *ctx, const char *name, const char **attrs)
            { static_cast<Document *>(ctx)->begin(name, {attrs}); },
            [](void *ctx, const char *) { static_cast<Document *>(ctx)->finish(); });
        XML_SetCharacterDataHandler(
            parser, [](void *ctx, const char *s, int len)
            { static_cast<Document *>(ctx)->characters({s, static_cast<std::size_t>(len)}); });
        XML_SetStartDoctypeDeclHandler(parser,
                                       [](void *ctx, const char *, const char *, const char *, int)
                                       { static_cast<Document *>(ctx)->fail(); });
        XML_SetParamEntityParsing(parser, XML_PARAM_ENTITY_PARSING_NEVER);
        const auto status = XML_Parse(parser, reinterpret_cast<const char *>(xml.data()),
                                      static_cast<int>(xml.size()), XML_TRUE);
        XML_ParserFree(parser);
        return status == XML_STATUS_OK && !failed && body;
    }
};

bool Inflate(TextBytes data, std::size_t limit, Bytes &out)
{
    z_stream stream{};
    stream.next_in = const_cast<Bytef *>(data.data());
    stream.avail_in = static_cast<unsigned>(data.size());
    if (inflateInit2(&stream, MAX_WBITS + 16) != Z_OK)
        return false;
    int status = Z_OK;
    while (status == Z_OK && stream.total_out < limit)
    {
        const auto offset = stream.total_out;
        out.resize(std::min<std::size_t>(offset + 16384, limit));
        stream.next_out = out.data() + offset;
        stream.avail_out = static_cast<unsigned>(out.size() - offset);
        status = inflate(&stream, Z_NO_FLUSH);
    }
    const bool complete = status == Z_STREAM_END && !stream.avail_in;
    out.resize(stream.total_out);
    inflateEnd(&stream);
    return complete;
}
} // namespace

bool TtmlInput::document(TextBytes xml, Time start, Time end, std::span<const TextBytes> images)
{
    Bytes plain;
    if (xml.size() >= 2 && xml[0] == 0x1f && xml[1] == 0x8b)
    {
        if (!Inflate(xml, bytes_left, plain))
            return false;
        xml = plain;
    }
    if (xml.empty() || xml.size() > bytes_left || start >= end || track.timescale <= 0)
        return false;
    bytes_left -= xml.size();
    Document doc(*this, images);
    if (!doc.read(xml))
        return false;

    // TTML normally names media times even inside stpp samples. Choose one
    // clock for the entire document before clipping its cues to the sample.
    Wide offset =
        Wide(track.period_start_us) - Wide(track.presentation_offset) * second / track.timescale;
    const auto intersects = [&](Wide base)
    {
        return std::any_of(doc.cues.begin(), doc.cues.end(),
                           [&](const TextCue &cue) {
                               return base + cue.start_us < end &&
                                      (cue.end_us == maximum || base + cue.end_us > start);
                           });
    };
    if (!intersects(offset))
    {
        if (intersects(track.period_start_us))
            offset = track.period_start_us;
        else if (intersects(ref.start_us))
            offset = ref.start_us;
        else if (std::all_of(doc.cues.begin(), doc.cues.end(),
                             [&](const TextCue &cue) {
                                 return cue.start_us < end - start &&
                                        (cue.end_us == maximum || cue.end_us <= end - start);
                             }))
            offset = start;
    }
    for (auto &cue : doc.cues)
    {
        const auto begin = std::max<Wide>(start, offset + cue.start_us);
        const auto finish =
            cue.end_us == maximum ? Wide(end) : std::min<Wide>(end, offset + cue.end_us);
        if (finish <= begin || finish == maximum)
            continue;
        if (cues.size() >= max_cues)
            return false;
        cue.start_us = static_cast<Time>(begin);
        cue.end_us = static_cast<Time>(finish);
        cues.push_back(std::move(cue));
    }
    return true;
}

bool RenderImage(const CaptionImage &image, TextBytes bytes, SubtitleCue &cue)
{
    png_image png{};
    png.version = PNG_IMAGE_VERSION;
    if (bytes.empty() || bytes.size() > 2 * 1024 * 1024 ||
        !png_image_begin_read_from_memory(&png, bytes.data(), bytes.size()))
        return false;
    const auto width = image.width ? image.width : png.width;
    const auto height = image.height ? image.height : png.height;
    if (!png.width || !png.height || png.width > 3840 || png.height > 2160 ||
        image.x >= image.canvas_width || image.y >= image.canvas_height || width > 3840 ||
        height > 2160 || width > image.canvas_width - image.x ||
        height > image.canvas_height - image.y)
    {
        png_image_free(&png);
        return false;
    }
    // Match the compositor's native ARGB words. Normal IMSC regions are
    // the size of their PNG and need just one pixel buffer.
    png.format = std::endian::native == std::endian::little ? PNG_FORMAT_BGRA : PNG_FORMAT_ARGB;
    SubtitleBitmap bitmap;
    bitmap.x = image.x;
    bitmap.y = image.y;
    bitmap.width = width;
    bitmap.height = height;
    bitmap.argb.resize(static_cast<std::size_t>(png.width) * png.height);
    if (!png_image_finish_read(&png, nullptr, bitmap.argb.data(), 0, nullptr))
    {
        png_image_free(&png);
        return false;
    }
    if (width != png.width || height != png.height)
    {
        auto source = std::move(bitmap.argb);
        bitmap.argb.resize(static_cast<std::size_t>(width) * height);
        for (unsigned y = 0; y < height; ++y)
            for (unsigned x = 0; x < width; ++x)
                bitmap.argb[y * width + x] =
                    source[(y * png.height / height) * png.width + x * png.width / width];
    }
    cue.canvas_width = image.canvas_width;
    cue.canvas_height = image.canvas_height;
    cue.bitmaps.push_back(std::move(bitmap));
    return true;
}
} // namespace iptv::dash
