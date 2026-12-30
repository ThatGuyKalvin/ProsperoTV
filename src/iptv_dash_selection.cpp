// ProsperoTV - DASH rendition and language selection.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "iptv_dash_player.h"

#include <algorithm>

namespace iptv::dash
{
namespace
{
iptv_hls_quality_t Describe(const Track &track)
{
    return {static_cast<std::uint64_t>(track.bandwidth), track.width, track.height,
            VideoCodec(track.codec, track.width, track.height), IPTV_HLS_VIDEO_RANGE_UNKNOWN};
}

bool SameAudio(const Track &a, const Track &b)
{
    return a.language == b.language && a.label == b.label && a.description == b.description &&
           a.hearing_impaired == b.hearing_impaired && a.commentary == b.commentary;
}
} // namespace

const Audio *Choices::find(std::uint32_t pid) const
{
    for (const auto &entry : audio)
        if (entry.pid == pid)
            return &entry;
    return nullptr;
}

bool Selection::supported(const Track &track)
{
    if (track.protected_content)
        return false;
    if (track.subtitle())
        return track.language.size() <= 32 && track.label.size() <= 128;
    if (track.kind == Kind::audio)
        return track.codec.empty() || track.codec.starts_with("mp4a") || track.codec == "ac-3" ||
               track.codec == "ec-3";
    iptv_hls_limits_t limits{};
    iptv_hls_default_limits(&limits);
    const auto q = Describe(track);
    return q.codec != IPTV_HLS_CODEC_UNSUPPORTED && q.width <= limits.max_width &&
           q.height <= limits.max_height && q.bandwidth <= limits.max_bandwidth;
}

void Selection::addCaption(Choices &choices, const Track &track)
{
    if (choices.captions.size() >= Subtitles::max_tracks || !supported(track))
        return;
    // Representation IDs commonly change at a Period cut. Use the metadata
    // the subtitles menu uses when restoring a selection on quality changes.
    unsigned ordinal = 0;
    for (const auto &item : choices.captions)
    {
        if (item.info.language == track.language && item.info.title == track.label &&
            item.info.forced == track.forced &&
            item.info.hearing_impaired == track.hearing_impaired)
        {
            if (item.track.adaptation_index == track.adaptation_index)
                return;
            ++ordinal;
        }
    }
    CaptionKey key{track.language, track.label, track.forced, track.hearing_impaired, ordinal};
    if (caption_ids_.size() >= 512 && !caption_ids_.contains(key))
        caption_ids_.clear();
    const auto [entry, inserted] = caption_ids_.try_emplace(std::move(key), next_caption_);
    if (inserted)
        ++next_caption_;
    const auto codec = track.ttml() ? SubtitleCodec::ttml : SubtitleCodec::webvtt;
    choices.captions.push_back(
        {{entry->second, codec, track.language, track.label, track.forced, track.hearing_impaired},
         track});
}

std::shared_ptr<Choices> Selection::choices(const Manifest &manifest, std::size_t period)
{
    const auto &p = manifest.periods[period];
    auto choices = std::make_shared<Choices>();
    choices->dynamic = manifest.dynamic;
    choices->duration_us =
        manifest.duration_us.value_or(manifest.periods.back().end_us.value_or(0));
    for (std::size_t i = 0; i < p.tracks.size(); ++i)
    {
        const auto &track = p.tracks[i];
        if (track.subtitle())
        {
            addCaption(*choices, track);
            continue;
        }
        if (track.kind == Kind::video)
        {
            const auto q = Describe(track);
            choices->video.push_back({q, i});
            continue;
        }
        // Bitrate alternatives within a single sound track are one menu row.
        auto existing =
            std::find_if(choices->audio.begin(), choices->audio.end(),
                         [&](const Audio &a)
                         {
                             return a.track.adaptation_index == track.adaptation_index &&
                                    a.track.codec == track.codec &&
                                    a.track.channels == track.channels && SameAudio(a.track, track);
                         });
        if (existing != choices->audio.end())
        {
            if (track.bandwidth > existing->track.bandwidth)
                existing->track = track;
            continue;
        }
        if (choices->audio.size() == IPTV_STREAM_MAX_AUDIO_TRACKS)
            continue;
        const auto group = track.adaptation_id.empty()
                               ? "#" + std::to_string(track.adaptation_index)
                               : track.adaptation_id;
        Identity key{group,          track.language,   track.label,       track.codec,
                     track.channels, track.commentary, track.description, track.hearing_impaired};
        // Keep IDs stable across reordering, but bound history on long-running channels.
        if (ids_.size() >= 512 && !ids_.contains(key))
            ids_.clear();
        const auto [entry, inserted] = ids_.try_emplace(std::move(key), next_pid_);
        if (inserted)
            ++next_pid_;
        choices->audio.push_back({entry->second, track});
    }
    const auto rank = [](const Audio &a)
    {
        const auto &t = a.track;
        return std::tuple(!t.commentary && !t.hearing_impaired, t.main, t.bandwidth);
    };
    if (!choices->audio.empty())
        choices->default_audio =
            std::max_element(choices->audio.begin(), choices->audio.end(),
                             [&](const auto &a, const auto &b) { return rank(a) < rank(b); })
                ->pid;

    // Same ordering as Best available in the HLS player. Keep a requested
    // rendition even if a very large ladder exceeds the menu capacity.
    auto &video = choices->video;
    iptv_hls_limits_t limits{};
    iptv_hls_default_limits(&limits);
    const auto order = [&](const Video &v)
    {
        const auto &q = v.quality;
        return std::tuple(std::uint64_t(q.width) * q.height, q.codec == limits.preferred_codec,
                          q.bandwidth, q.codec);
    };
    std::stable_sort(video.begin(), video.end(),
                     [&](const auto &a, const auto &b) { return order(a) > order(b); });
    video.erase(std::unique(video.begin(), video.end(), [](const auto &a, const auto &b)
                            { return SameQuality(a.quality, b.quality); }),
                video.end());
    select(*choices);
    if (video.size() > IPTV_HLS_MAX_VARIANTS)
    {
        if (choices->selected != IPTV_HLS_NO_VARIANT && choices->selected >= IPTV_HLS_MAX_VARIANTS)
        {
            video[IPTV_HLS_MAX_VARIANTS - 1] = video[choices->selected];
            choices->selected = IPTV_HLS_MAX_VARIANTS - 1;
        }
        video.resize(IPTV_HLS_MAX_VARIANTS);
    }
    return choices;
}

bool Selection::eligible(const iptv_hls_quality_t &q) const
{
    return q.bandwidth <= options_.ceiling && QualityFits(q, options_.quality) &&
           (q.bandwidth || (!options_.quality.bandwidth && !options_.automatic)) &&
           std::none_of(failed_.begin(), failed_.end(),
                        [&](const auto &v) { return SameQuality(q, v); });
}

void Selection::select(Choices &choices) const
{
    choices.selected = IPTV_HLS_NO_VARIANT;
    for (unsigned i = 0; i < choices.video.size(); ++i)
    {
        const auto &q = choices.video[i].quality;
        if (!eligible(q))
            continue;
        if (choices.selected == IPTV_HLS_NO_VARIANT)
            choices.selected = i;
        if (options_.quality.bandwidth && SameQuality(q, options_.quality))
        {
            choices.selected = i;
            break;
        }
    }
}

bool Selection::fail(Choices &choices, const Period *playing, Time position)
{
    const auto &q = choices.video[choices.selected].quality;
    if (playing)
    {
        // A failed segment can be replaced only at the same presentation
        // boundary. Segment numbers are local to a Representation.
        std::uint64_t best = 0;
        for (unsigned i = 0; i < choices.video.size(); ++i)
        {
            const auto &v = choices.video[i];
            if (v.quality.bandwidth <= best || v.quality.bandwidth >= q.bandwidth ||
                !eligible(v.quality) || !QualityFits(v.quality, q))
                continue;
            const auto ref = playing->tracks[v.index].next(position, INT64_MAX);
            if (!ref || !ref->independent || ref->start_us != position)
                continue;
            choices.selected = i;
            best = v.quality.bandwidth;
        }
        if (!best)
            return false;
    }
    if (failed_.size() == IPTV_HLS_MAX_VARIANTS)
        failed_.erase(failed_.begin());
    failed_.push_back(q);
    if (options_.automatic && q.bandwidth)
        options_.ceiling = std::min(options_.ceiling, q.bandwidth - 1);
    if (!playing)
        select(choices);
    return true;
}

std::uint32_t Selection::preferred(const Choices &choices) const
{
    if (!preference_)
        return choices.default_audio;
    if (!preference_->pid || choices.find(preference_->pid))
        return preference_->pid;
    // Some ads use different AdaptationSet and Representation identifiers.
    const auto &wanted = preference_->track;
    for (const auto &a : choices.audio)
        if (SameAudio(a.track, wanted))
            return a.pid;
    for (const auto &a : choices.audio)
        if (!wanted.language.empty() && a.track.language == wanted.language &&
            a.track.commentary == wanted.commentary &&
            a.track.hearing_impaired == wanted.hearing_impaired)
            return a.pid;
    return choices.default_audio;
}

void Selection::choose(const Audio *track)
{
    preference_ = track ? *track : Audio{};
}
} // namespace iptv::dash
