// ProsperoTV - Read one DASH initialization and media fragment into native samples.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "iptv_dash_player.h"
#include "iptv_dash_internal.h"
#include "iptv_dash_ttml.h"
#include "iptv_media.h"

extern "C"
{
#include <libavcodec/bsf.h>
#include <libavformat/avformat.h>
#include <libavutil/mem.h>
}
#include <algorithm>
#include <cstring>

namespace iptv::dash
{
namespace
{
using Bytes = std::span<const std::uint8_t>;
constexpr int io_size = 32768;

// Present two spans as one seekable file, without appending the fragment to
// another multi-megabyte allocation. The MOV demuxer has no network access.
struct Input
{
    Bytes init, media;
    Time at = 0;
    AVIOContext *io = nullptr;
    AVFormatContext *context = nullptr;
    AVBSFContext *filter = nullptr;
    AVPacket *packet = av_packet_alloc();

    ~Input()
    {
        av_packet_free(&packet);
        av_bsf_free(&filter);
        avformat_close_input(&context);
        if (io)
            av_freep(&io->buffer);
        avio_context_free(&io);
    }

    static int read(void *opaque, std::uint8_t *out, int count)
    {
        auto &file = *static_cast<Input *>(opaque);
        const auto position = static_cast<std::size_t>(file.at);
        const auto data = position < file.init.size()
                              ? file.init.subspan(position)
                              : file.media.subspan(position - file.init.size());
        if (data.empty())
            return AVERROR_EOF;
        const auto bytes = std::min(data.size(), static_cast<std::size_t>(count));
        std::memcpy(out, data.data(), bytes);
        file.at += bytes;
        return static_cast<int>(bytes);
    }

    static std::int64_t seek(void *opaque, std::int64_t offset, int whence)
    {
        auto &file = *static_cast<Input *>(opaque);
        const Time size = file.init.size() + file.media.size();
        whence &= ~AVSEEK_FORCE;
        if (whence == AVSEEK_SIZE)
            return size;
        const Time from = whence == SEEK_SET   ? 0
                          : whence == SEEK_CUR ? file.at
                          : whence == SEEK_END ? size
                                               : -1;
        if (from < 0 || offset < -from || offset > size - from)
            return AVERROR(EINVAL);
        return file.at = from + offset;
    }

    bool open(const char *format = "mov")
    {
        context = avformat_alloc_context();
        if (!context || !packet)
            return false;
        auto *buffer = static_cast<std::uint8_t *>(av_malloc(io_size));
        if (!buffer)
            return false;
        io = avio_alloc_context(buffer, io_size, 0, this, read, nullptr, seek);
        if (!io)
        {
            av_free(buffer);
            return false;
        }
        context->pb = io;
        context->flags |= AVFMT_FLAG_CUSTOM_IO;
        context->io_open = [](AVFormatContext *, AVIOContext **, const char *, int, AVDictionary **)
        { return AVERROR(EACCES); };
        context->max_streams = 8;
        const auto *demuxer = av_find_input_format(format);
        return demuxer && avformat_open_input(&context, nullptr, demuxer, nullptr) >= 0;
    }

    bool video(const AVStream &stream, iptv_stream_format_t &format)
    {
        const auto &par = *stream.codecpar;
        const bool avc = par.codec_id == AV_CODEC_ID_H264;
        if ((!avc && par.codec_id != AV_CODEC_ID_HEVC) || !par.extradata ||
            par.extradata_size < (avc ? 7 : 23) || par.extradata[0] != 1 || par.width < 1 ||
            par.height < 1 || par.width > 3840 || par.height > 2160)
            return false;
        format.video_pid = 1;
        format.video_codec = avc ? IPTV_STREAM_VIDEO_H264 : IPTV_STREAM_VIDEO_HEVC;
        format.video_stream_type = avc ? 0x1b : 0x24;
        format.video_profile = avc ? par.extradata[1] : par.extradata[1] & 31;
        format.video_level = par.extradata[avc ? 3 : 12];
        format.video_bit_depth = avc ? 8 : 8 + (par.extradata[17] & 7);
        format.video_chroma_format = IPTV_STREAM_CHROMA_420;
        format.visible_width = par.width;
        format.visible_height = par.height;
        format.coded_width = avc ? (par.width + 15) & ~15 : par.width;
        format.coded_height = avc ? (par.height + 15) & ~15 : par.height;
        const auto *bsf = av_bsf_get_by_name(avc ? "h264_mp4toannexb" : "hevc_mp4toannexb");
        if (!bsf || av_bsf_alloc(bsf, &filter) < 0 ||
            avcodec_parameters_copy(filter->par_in, &par) < 0)
            return false;
        filter->time_base_in = stream.time_base;
        return av_bsf_init(filter) >= 0;
    }
};

bool AudioInfo(const AVCodecParameters &par, iptv_stream_format_t &format)
{
    if (par.sample_rate <= 0 || par.ch_layout.nb_channels <= 0)
        return false;
    format.audio_sample_rate = par.sample_rate;
    format.audio_channels = par.ch_layout.nb_channels;
    switch (par.codec_id)
    {
    case AV_CODEC_ID_AAC:
        format.audio_stream_type = 0x0f;
        break;
    case AV_CODEC_ID_AC3:
        format.audio_stream_type = 0x81;
        break;
    case AV_CODEC_ID_EAC3:
        format.audio_stream_type = 0x87;
        break;
    default:
        return false;
    }
    return true;
}

bool Adts(const AVCodecParameters &par, std::vector<std::uint8_t> &output, int length)
{
    if (!par.extradata || par.extradata_size < 2 || length > 8191 - 7)
        return false;
    const auto *config = par.extradata;
    const unsigned type = config[0] >> 3;
    const unsigned rate = ((config[0] & 7) << 1) | (config[1] >> 7);
    const unsigned channels = (config[1] >> 3) & 15;
    if ((!type || type > 4) && type != 5 && type != 29)
        return false;
    if (rate >= 13 || !channels || channels > 7)
        return false;
    const unsigned profile = type > 4 ? 1 : type - 1;
    const auto size = static_cast<unsigned>(length + 7);
    output.resize(size);
    output[0] = 0xff;
    output[1] = 0xf1;
    output[2] = (profile << 6) | (rate << 2) | (channels >> 2);
    output[3] = ((channels & 3) << 6) | (size >> 11);
    output[4] = size >> 3;
    output[5] = ((size & 7) << 5) | 31;
    output[6] = 0xfc;
    return true;
}

bool Unpack(Input &input, const Track &track, Fragment &result, ChunkTiming *timing)
{
    if (!input.open() || (timing && input.context->nb_streams != 1))
        return false;
    const bool video = track.kind == Kind::video;
    AVStream *stream = nullptr;
    for (unsigned i = 0; i < input.context->nb_streams; ++i)
    {
        auto *candidate = input.context->streams[i];
        if (candidate->codecpar->codec_type == (video ? AVMEDIA_TYPE_VIDEO : AVMEDIA_TYPE_AUDIO))
        {
            if (stream)
                return false;
            stream = candidate;
        }
    }
    if (!stream || stream->time_base.num <= 0 || stream->time_base.den <= 0 ||
        (video ? !input.video(*stream, result.format)
               : !AudioInfo(*stream->codecpar, result.format)))
        return false;
    const auto clock = stream->time_base;
    const auto scale = [&](Time tick) { return Wide(tick) * clock.num * second / clock.den; };
    const Wide shift =
        Wide(track.period_start_us) - Wide(track.presentation_offset) * second / track.timescale;
    AVPacket *packet = input.packet;
    Time first = maximum, end = 0;
    int status;
    while ((status = av_read_frame(input.context, packet)) >= 0)
    {
        if (packet->stream_index != stream->index)
        {
            av_packet_unref(packet);
            continue;
        }
        if (packet->flags & AV_PKT_FLAG_CORRUPT ||
            av_packet_get_side_data(packet, AV_PKT_DATA_ENCRYPTION_INFO, nullptr))
            return false;
        if (video && (av_bsf_send_packet(input.filter, packet) < 0 ||
                      av_bsf_receive_packet(input.filter, packet) < 0))
            return false;
        if (packet->size <= 0 || packet->pts == AV_NOPTS_VALUE || packet->dts == AV_NOPTS_VALUE ||
            result.samples.size() >= 16384 || result.bytes + packet->size > 32 * 1024 * 1024)
            return false;
        const Wide pts = shift + scale(packet->pts);
        const Wide dts = shift + scale(packet->dts);
        const auto span = scale(packet->duration);
        if (span > 10 * second || span < 0)
            return false;
        Time duration = static_cast<Time>(span);
        if (duration <= 0)
        {
            if (!video)
                duration = (result.format.audio_stream_type == 0x0f ? 1024LL : 1536LL) * second /
                           result.format.audio_sample_rate;
            else if (track.rate_numerator)
                duration = second * track.rate_denominator / track.rate_numerator;
        }
        if (duration <= 0 || duration > 10 * second || pts < -maximum || pts + duration > maximum ||
            dts < -maximum || dts > maximum)
            return false;
        if (timing)
        {
            if (dts + duration > maximum || timing->packets >= 16384)
                return false;
            if (!timing->packets)
                timing->first_dts = static_cast<Time>(dts);
            else if (dts < Wide(timing->next_dts) - 1000 || dts > Wide(timing->next_dts) + 1000)
                return false;
            timing->next_dts = static_cast<Time>(dts) + duration;
            ++timing->packets;
        }
        const auto start = static_cast<Time>(pts);
        if (start + duration > track.period_start_us &&
            (!track.period_end_us || start < *track.period_end_us))
        {
            Sample sample{
                std::max(start, track.period_start_us), static_cast<Time>(dts), duration, {}, video,
                (packet->flags & AV_PKT_FLAG_KEY) != 0};
            if (timing)
                sample.duration_us =
                    std::min(start + duration, track.period_end_us.value_or(maximum)) -
                    sample.pts_us;
            if (!video && stream->codecpar->codec_id == AV_CODEC_ID_AAC)
            {
                if (!Adts(*stream->codecpar, sample.data, packet->size))
                    return false;
                std::memcpy(sample.data.data() + 7, packet->data, packet->size);
            }
            else
                sample.data.assign(packet->data, packet->data + packet->size);
            first = std::min(first, sample.pts_us);
            end = std::max(end, start + duration);
            result.bytes += sample.data.size();
            result.samples.push_back(std::move(sample));
        }
        av_packet_unref(packet);
    }
    if (status != AVERROR_EOF)
        return false;
    // A one-sample chunk can contain just the encoder delay before a
    // Period, or a trailing packet clipped by the next Period.
    if (result.samples.empty())
        return timing && timing->packets;
    result.start_us = first;
    result.end_us = std::min(end, track.period_end_us.value_or(maximum));
    // A later chunk can carry B-frames that fill this one's presentation
    // interval. The incremental reader checks coverage across that cut.
    if (timing)
        return true;
    // A min/max PTS range alone counts missing samples as playable time.
    // Check presentation coverage without changing the decoder's order.
    std::vector<std::pair<Time, Time>> intervals;
    intervals.reserve(result.samples.size());
    for (const auto &sample : result.samples)
        intervals.emplace_back(sample.pts_us, sample.duration_us);
    if (video)
        std::sort(intervals.begin(), intervals.end());
    auto covered = first;
    for (const auto &[start, duration] : intervals)
    {
        if (start - covered > 1000)
            return false;
        covered = std::max(covered, start + duration);
    }
    return true;
}

// The MOV demuxer returns the timed sample as data for the wvtt sample
// entry. A sample contains zero or more simultaneous cues, each with its
// own payload. Container metadata is never passed to the text decoder.
struct Box
{
    std::string_view type;
    Bytes payload;
};

bool ReadBox(Bytes &input, Box &box)
{
    if (input.size() < 8)
        return false;
    const auto number = [](Bytes data)
    {
        std::uint64_t n = 0;
        for (auto b : data)
            n = (n << 8) | b;
        return n;
    };
    auto size = number(input.first(4));
    box.type = {reinterpret_cast<const char *>(input.data() + 4), 4};
    std::size_t header = 8;
    if (size == 1)
    {
        if (input.size() < 16)
            return false;
        size = number(input.subspan(8, 8));
        header = 16;
    }
    else if (!size)
        size = input.size();
    if (size < header || size > input.size())
        return false;
    box.payload = input.subspan(header, size - header);
    input = input.subspan(size);
    return true;
}

// FFmpeg exposes stpp packets as the complete sample. In the IMSC image
// profile the first subsample is the XML and the remaining ones are PNGs.
using SubsampleMap = std::map<unsigned, std::vector<unsigned>>;
bool ReadUnsigned(Bytes &bytes, unsigned count, unsigned &value)
{
    if (bytes.size() < count)
        return false;
    value = 0;
    for (auto byte : bytes.first(count))
        value = (value << 8) | byte;
    bytes = bytes.subspan(count);
    return true;
}

bool ReadSubs(Bytes bytes, unsigned base, SubsampleMap &sizes)
{
    unsigned version, entries;
    if (!ReadUnsigned(bytes, 4, version) || (version >> 24) > 1 ||
        !ReadUnsigned(bytes, 4, entries) || entries > 8192)
        return false;
    for (unsigned n = 0; n < entries; ++n)
    {
        unsigned delta, count;
        if (!ReadUnsigned(bytes, 4, delta) || !delta || delta > 8192 - base ||
            !ReadUnsigned(bytes, 2, count) || count > 65)
            return false;
        base += delta;
        if (!count)
            continue;
        auto [item, inserted] = sizes.try_emplace(base);
        if (!inserted)
            return false;
        for (unsigned i = 0; i < count; ++i)
        {
            unsigned size;
            if (!ReadUnsigned(bytes, (version >> 24) ? 4 : 2, size) || !size || bytes.size() < 6)
                return false;
            item->second.push_back(size);
            bytes = bytes.subspan(6);
        }
    }
    return bytes.empty();
}

bool Subsamples(Bytes bytes, SubsampleMap &sizes, unsigned &base, unsigned depth = 0)
{
    if (depth > 6)
        return false;
    const auto first = base;
    while (!bytes.empty())
    {
        Box box;
        if (!ReadBox(bytes, box))
            return false;
        if (box.type == "subs")
        {
            if (!ReadSubs(box.payload, first, sizes))
                return false;
        }
        else if (box.type == "trun")
        {
            unsigned flags, count;
            if (!ReadUnsigned(box.payload, 4, flags) || !ReadUnsigned(box.payload, 4, count) ||
                count > 8192 - base)
                return false;
            base += count;
        }
        else if (box.type == "moof" || box.type == "traf" || box.type == "moov" ||
                 box.type == "trak" || box.type == "mdia" || box.type == "minf" ||
                 box.type == "stbl")
        {
            if (!Subsamples(box.payload, sizes, base, depth + 1))
                return false;
        }
    }
    return true;
}

bool UnpackTtml(Input &input, TtmlInput &ttml)
{
    if (!input.open() || input.context->nb_streams != 1)
        return false;
    const auto *stream = input.context->streams[0];
    const auto &codec = *stream->codecpar;
    const auto clock = stream->time_base;
    if (clock.num <= 0 || clock.den <= 0 ||
        (codec.codec_tag != MKTAG('s', 't', 'p', 'p') &&
         codec.codec_tag != MKTAG('d', 'f', 'x', 'p')))
        return false;
    unsigned count = 0;
    SubsampleMap sizes;
    if (!Subsamples(input.media, sizes, count))
        return false;
    const auto &track = ttml.track;
    const auto &ref = ttml.ref;
    const Wide shift =
        Wide(track.period_start_us) - Wide(track.presentation_offset) * second / track.timescale;
    const auto scale = [&](Wide ticks) { return shift + ticks * clock.num * second / clock.den; };
    auto *packet = input.packet;
    unsigned number = 0;
    int status;
    while ((status = av_read_frame(input.context, packet)) >= 0)
    {
        if (++number > 8192 || packet->pts == AV_NOPTS_VALUE || packet->duration < 0 ||
            packet->size <= 0 || packet->size > 2 * 1024 * 1024 ||
            packet->flags & AV_PKT_FLAG_CORRUPT ||
            av_packet_get_side_data(packet, AV_PKT_DATA_ENCRYPTION_INFO, nullptr))
            return false;
        const auto start = std::max<Wide>(ref.start_us, scale(packet->pts));
        const auto end =
            packet->duration
                ? std::min<Wide>(ref.end_us, scale(Wide(packet->pts) + packet->duration))
                : Wide(ref.end_us);
        if (start < end)
        {
            Bytes xml(packet->data, static_cast<std::size_t>(packet->size));
            std::vector<Bytes> images;
            if (const auto item = sizes.find(number); item != sizes.end())
            {
                auto rest = xml;
                for (auto size : item->second)
                {
                    if (size > rest.size())
                        return false;
                    if (rest.size() == static_cast<unsigned>(packet->size))
                        xml = rest.first(size);
                    else
                        images.push_back(rest.first(size));
                    rest = rest.subspan(size);
                }
                if (!rest.empty())
                    return false;
            }
            if (!ttml.document(xml, static_cast<Time>(start), static_cast<Time>(end), images))
                return false;
        }
        av_packet_unref(packet);
    }
    return status == AVERROR_EOF && number && (sizes.empty() || sizes.rbegin()->first <= number);
}

bool AddText(Bytes text, Time start, Time end, std::vector<TextCue> &cues)
{
    if (text.empty())
        return true;
    if (text.size() > 8192 || cues.size() >= 8192 || std::memchr(text.data(), 0, text.size()))
        return false;
    cues.push_back(
        {start, end, std::string(reinterpret_cast<const char *>(text.data()), text.size())});
    return true;
}

bool SampleText(Bytes data, Time start, Time end, std::vector<TextCue> &cues)
{
    unsigned boxes = 0;
    while (!data.empty())
    {
        Box cue;
        if (++boxes > 128 || !ReadBox(data, cue))
            return false;
        if (cue.type != "vttc")
            continue; // vtte is a timed interval with no text.
        while (!cue.payload.empty())
        {
            Box field;
            if (++boxes > 128 || !ReadBox(cue.payload, field))
                return false;
            if (field.type == "payl" && !AddText(field.payload, start, end, cues))
                return false;
        }
    }
    return true;
}

bool UnpackText(Input &input, bool mp4, std::vector<TextCue> &cues)
{
    if (!mp4)
    {
        std::string_view text(reinterpret_cast<const char *>(input.media.data()),
                              input.media.size());
        if (text.starts_with("\xef\xbb\xbf"))
            text.remove_prefix(3);
        if (!text.starts_with("WEBVTT") ||
            (text.size() > 6 && text.find_first_of(" \t\r\n", 6) != 6) ||
            text.find('\0') != text.npos || std::count(text.begin(), text.end(), '\n') > 65536)
            return false;
    }
    if (!input.open(mp4 ? "mov" : "webvtt") || input.context->nb_streams != 1)
        return false;
    const auto *stream = input.context->streams[0];
    const auto time_base = stream->time_base;
    if (time_base.num <= 0 || time_base.den <= 0 ||
        (mp4 ? stream->codecpar->codec_tag != MKTAG('w', 'v', 't', 't')
             : stream->codecpar->codec_id != AV_CODEC_ID_WEBVTT))
        return false;
    const auto scale = [&](Wide tick) { return tick * time_base.num * second / time_base.den; };
    auto *packet = input.packet;
    int result;
    unsigned packets = 0;
    while ((result = av_read_frame(input.context, packet)) >= 0)
    {
        if (++packets > 16384 || packet->size < 0 ||
            packet->size > static_cast<int>(Subtitles::max_packet) ||
            packet->pts == AV_NOPTS_VALUE || packet->duration <= 0 ||
            packet->flags & AV_PKT_FLAG_CORRUPT ||
            av_packet_get_side_data(packet, AV_PKT_DATA_ENCRYPTION_INFO, nullptr))
            return false;
        const auto start = scale(packet->pts);
        const auto end = scale(Wide(packet->pts) + packet->duration);
        if (start < -maximum || end > maximum || end <= start || end - start > 600 * second)
            return false;
        const Bytes data(packet->data, static_cast<std::size_t>(packet->size));
        if (mp4 ? !SampleText(data, start, end, cues) : !AddText(data, start, end, cues))
            return false;
        av_packet_unref(packet);
    }
    return result == AVERROR_EOF && (!mp4 || packets);
}
} // namespace

bool Extract(const Track &track, const Segment &ref, Bytes init, Bytes media, Fragment &out,
             std::string &error, ChunkTiming *timing)
{
    ConfigureMediaDemux();
    Input input{init, media};
    Fragment fragment;
    if (timing)
        *timing = {};
    if (track.protected_content || !Unpack(input, track, fragment, timing))
    {
        error = "Unsupported or malformed DASH fragment.";
        return false;
    }
    if (!fragment.samples.empty() &&
        (fragment.end_us <= ref.start_us || fragment.start_us >= ref.end_us))
    {
        error = "DASH fragment is outside its presentation interval.";
        return false;
    }
    out = std::move(fragment);
    return true;
}

bool ExtractTtml(const Track &track, const Segment &ref, Bytes init, Bytes media,
                 std::vector<TextCue> &out)
{
    if (!track.ttml() || track.protected_content || track.timescale <= 0 || media.empty() ||
        media.size() > 2 * 1024 * 1024 || init.size() > max_index_bytes)
        return false;
    TtmlInput ttml{track, ref, {}};
    if (track.kind == Kind::mp4_ttml)
    {
        ConfigureMediaDemux();
        Input input{init, media};
        if (!UnpackTtml(input, ttml))
            return false;
    }
    else if (!ttml.document(media, ref.start_us, ref.end_us))
        return false;
    std::stable_sort(ttml.cues.begin(), ttml.cues.end(),
                     [](const auto &a, const auto &b) { return a.start_us < b.start_us; });
    out = std::move(ttml.cues);
    return true;
}

bool ExtractWebVtt(const Track &track, const Segment &ref, Bytes init, Bytes media,
                   std::vector<TextCue> &out)
{
    if (track.protected_content || !track.subtitle() || track.ttml() || track.timescale <= 0 ||
        media.empty() || media.size() > 2 * 1024 * 1024 || init.size() > 1024 * 1024)
        return false;
    ConfigureMediaDemux();
    const bool mp4 = track.kind == Kind::mp4_webvtt;
    Input input{mp4 ? init : Bytes{}, media};
    std::vector<TextCue> cues;
    if (!UnpackText(input, mp4, cues))
        return false;

    Wide offset =
        Wide(track.period_start_us) - Wide(track.presentation_offset) * second / track.timescale;
    const auto matches = [&](Wide base)
    {
        return std::any_of(
            cues.begin(), cues.end(), [&](const TextCue &cue)
            { return base + cue.start_us < ref.end_us && base + cue.end_us > ref.start_us; });
    };
    // Raw text normally uses the Period's media clock. Some segmenters
    // restart at zero. Use the local clock only if the whole document fits
    // that segment and the normal clock would place every cue outside it.
    if (!mp4 && track.address != Address::single && !matches(offset))
    {
        if (matches(track.period_start_us))
            offset = track.period_start_us;
        else if (std::all_of(
                     cues.begin(), cues.end(), [&](const TextCue &cue)
                     { return cue.start_us >= 0 && cue.end_us <= ref.end_us - ref.start_us; }))
            offset = ref.start_us;
    }
    std::vector<TextCue> accepted;
    for (auto &cue : cues)
    {
        const auto start = std::max<Wide>(track.period_start_us, offset + cue.start_us);
        const auto end = std::min<Wide>(track.period_end_us.value_or(maximum), offset + cue.end_us);
        if (end <= start || end <= ref.start_us || start >= ref.end_us)
            continue;
        accepted.push_back({static_cast<Time>(start), static_cast<Time>(end), std::move(cue.text)});
    }
    std::stable_sort(accepted.begin(), accepted.end(),
                     [](const auto &a, const auto &b) { return a.start_us < b.start_us; });
    out = std::move(accepted);
    return true;
}
} // namespace iptv::dash
