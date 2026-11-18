/* ProsperoTV - bounded linked loudness leveling at the 48 kHz output sink.
 * Copyright (C) 2026 BlackBearReloaded
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef IPTV_AUDIO_NORMALIZE_H
#define IPTV_AUDIO_NORMALIZE_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C"
{
#endif
#define IPTV_NORMALIZE_RATE 48000u
#define IPTV_NORMALIZE_WINDOWS 30u
#define IPTV_NORMALIZE_LOOKAHEAD 240u /* 5 ms; louder presets only. */
#define IPTV_NORMALIZE_HOLD 1440u     /* 30 ms limiter hold; at least the look-ahead. */
#define IPTV_NORMALIZE_HOLD_CHUNK 48u /* Hold minimum kept per 1 ms. */
#define IPTV_NORMALIZE_OFF 0
#define IPTV_NORMALIZE_STANDARD 1
#define IPTV_NORMALIZE_LOUDER 2
#define IPTV_NORMALIZE_SPEAKER 3

    typedef struct iptv_audio_normalizer
    {
        double shelf[8][2], highpass[8][2];
        double windows[IPTV_NORMALIZE_WINDOWS], window_sum, energy_sum;
        double gain_db, limiter_gain, loudness_lufs;
        uint32_t window_frames, window_count, window_position;
        uint64_t limited_blocks;
        int enabled, meter_valid;
        unsigned channels;
        int32_t delayed[IPTV_NORMALIZE_LOOKAHEAD + 1][8];
        double required[IPTV_NORMALIZE_LOOKAHEAD + 1];
        unsigned delay_position;
        /* Attack-envelope minimum per 1 ms chunk over the last hold period. */
        double hold_chunks[IPTV_NORMALIZE_HOLD / IPTV_NORMALIZE_HOLD_CHUNK];
        double hold_partial, hold_floor;
        unsigned hold_fill, hold_position;
    } iptv_audio_normalizer_t;

    /* Resets all channel history. Disabled processing is bit-for-bit transparent. */
    void iptv_audio_normalizer_reset(iptv_audio_normalizer_t *state);
    /* Interleaved stereo S16 only, after downmix/resampling and before user volume.
     * K-weighted rolling loudness control, not a certified integrated R128 meter.
     * Presets: Off=0, Standard=1 (-23), Louder=2 (-18), Speaker boost=3 (-14 LUFS).
     * Standard retains the original limiter; louder presets use a 5 ms look-ahead
     * envelope with 30 ms hold and 100 ms dB-domain release.
     * Gain [-18,+18] dB, rise 3 dB/s, fall 12 dB/s (24 dB/s on louder presets).
     * Gate -50 LUFS; -1 dBFS sample-peak ceiling (not true peak). */
    void iptv_audio_normalizer_process(iptv_audio_normalizer_t *state, int16_t *pcm, size_t frames,
                                       int preset);
    /* Supports 2, 6 or 8 channels in FL FR FC LFE BL BR SL SR order.
     * LFE is excluded from loudness, but included in the linked peak limiter. */
    void iptv_audio_normalizer_process_channels(iptv_audio_normalizer_t *state, int16_t *pcm,
                                                size_t frames, unsigned channels, int preset);
#ifdef __cplusplus
}
#endif
#endif
