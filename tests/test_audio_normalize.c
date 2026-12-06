/* ProsperoTV - behavioral regression tests for loudness leveling.
 * Copyright (C) 2026 BlackBearReloaded
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "iptv_audio_normalize.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FRAMES 256u
#define PI 3.14159265358979323846

static void tone(int16_t pcm[FRAMES * 2], size_t offset, double amplitude)
{
    for (size_t i = 0; i < FRAMES; ++i)
        pcm[i * 2] = pcm[i * 2 + 1] =
            (int16_t)(amplitude * sin(2.0 * PI * 1000.0 * (double)(offset + i) / 48000.0));
}

static void advance(iptv_audio_normalizer_t *n, double amplitude, unsigned seconds)
{
    int16_t pcm[FRAMES * 2];
    for (size_t i = 0; i < (size_t)seconds * 48000; i += FRAMES)
    {
        tone(pcm, i, amplitude);
        const double before = n->gain_db;
        iptv_audio_normalizer_process(n, pcm, FRAMES, 1);
        assert(n->gain_db >= -18.000001 && n->gain_db <= 18.000001);
        assert(n->gain_db - before <= 3.0 * FRAMES / 48000.0 + 0.000001);
        assert(before - n->gain_db <= 12.0 * FRAMES / 48000.0 + 0.000001);
        for (unsigned j = 0; j < FRAMES * 2; ++j)
            assert(pcm[j] >= -29203 && pcm[j] <= 29203);
    }
}

static void surround_checks(void)
{
    for (unsigned channels = 6; channels <= 8; channels += 2)
    {
        double loudness[8] = {0};
        for (unsigned active = 0; active < channels; ++active)
        {
            iptv_audio_normalizer_t n;
            iptv_audio_normalizer_reset(&n);
            int16_t pcm[FRAMES * 8];
            for (unsigned at = 0; at < 48000; at += FRAMES)
            {
                memset(pcm, 0, sizeof(pcm));
                for (unsigned i = 0; i < FRAMES; ++i)
                    pcm[i * channels + active] =
                        (int16_t)(6000 * sin(2 * PI * 1000 * (at + i) / 48000));
                iptv_audio_normalizer_process_channels(&n, pcm, FRAMES, channels, 1);
                for (unsigned i = 0; i < FRAMES; ++i)
                    for (unsigned c = 0; c < channels; ++c)
                        if (c != active)
                            assert(pcm[i * channels + c] == 0);
            }
            loudness[active] = n.loudness_lufs;
            if (active == 3)
                assert(!n.meter_valid && n.gain_db == 0);
            else
                assert(n.meter_valid);
        }
        assert(fabs(loudness[0] - loudness[2]) < 0.0001);
        for (unsigned c = 4; c < channels; ++c)
            assert(fabs(loudness[c] - loudness[0] - 10 * log10(1.41)) < 0.0001);
        iptv_audio_normalizer_t n;
        iptv_audio_normalizer_reset(&n);
        int16_t pcm[8] = {10000, 5000, 2500, 32767, -5000, 0, 0, 0};
        iptv_audio_normalizer_process_channels(&n, pcm, 1, channels, 1);
        assert(pcm[3] <= 29203 && n.limited_blocks == 1);
        assert(abs(pcm[0] - 2 * pcm[1]) <= 2 && pcm[1] == -pcm[4]);
        iptv_audio_normalizer_process_channels(&n, pcm, 1, 2, 1);
        assert(n.channels == 2 && n.window_frames == 1); /* Layout changes clear history. */
    }
}

static void preset_checks(void)
{
    enum
    {
        COUNT = 4096
    };
    int16_t source[COUNT * 2], whole[COUNT * 2], split[COUNT * 2];
    for (unsigned i = 0; i < COUNT; ++i)
    {
        source[i * 2] = i % 511 == 0 ? 32766 : 10000;
        source[i * 2 + 1] = source[i * 2] / 2;
    }
    for (int preset = IPTV_NORMALIZE_LOUDER; preset <= IPTV_NORMALIZE_SPEAKER; ++preset)
    {
        iptv_audio_normalizer_t a, b;
        iptv_audio_normalizer_reset(&a);
        iptv_audio_normalizer_reset(&b);
        memcpy(whole, source, sizeof(source));
        memcpy(split, source, sizeof(source));
        iptv_audio_normalizer_process(&a, whole, COUNT, preset);
        for (unsigned i = 0; i < COUNT; ++i)
            iptv_audio_normalizer_process(&b, split + i * 2, 1, preset);
        /* Before meter acquisition, changing call boundaries must not change
         * look-ahead, attack or release, including a transient at frame zero. */
        assert(memcmp(whole, split, sizeof(whole)) == 0);
        for (unsigned i = 0; i < COUNT; ++i)
        {
            assert(abs(whole[i * 2]) <= 29203);
            assert(abs(whole[i * 2] - 2 * whole[i * 2 + 1]) <= 2);
            if (i < IPTV_NORMALIZE_LOOKAHEAD)
                assert(whole[i * 2] == 0);
            else if (i > IPTV_NORMALIZE_LOOKAHEAD && (i - IPTV_NORMALIZE_LOOKAHEAD) % 511 != 0 &&
                     (i - IPTV_NORMALIZE_LOOKAHEAD - 1) % 511 != 0)
                assert(abs(whole[i * 2] - whole[(i - 1) * 2]) <= 43);
        }
        /* Look-ahead: the frame before each delayed peak is already reduced. */
        for (unsigned k = 511; k + IPTV_NORMALIZE_LOOKAHEAD < COUNT; k += 511)
            assert(whole[(k + IPTV_NORMALIZE_LOOKAHEAD - 1) * 2] < 10000 * 0.95);
        assert(a.limited_blocks > 0);
        /* Switching to bypass must clear delayed content and be transparent. */
        memcpy(split, source, sizeof(source));
        iptv_audio_normalizer_process(&a, split, COUNT, IPTV_NORMALIZE_OFF);
        assert(memcmp(split, source, sizeof(source)) == 0 && a.delay_position == 0);
        /* A short final sample survives when the caller drains with silence. */
        iptv_audio_normalizer_reset(&a);
        int16_t tail[(IPTV_NORMALIZE_LOOKAHEAD + 1) * 2] = {1234, -1234};
        iptv_audio_normalizer_process(&a, tail, IPTV_NORMALIZE_LOOKAHEAD + 1, preset);
        assert(tail[IPTV_NORMALIZE_LOOKAHEAD * 2] == 1234);
        assert(tail[IPTV_NORMALIZE_LOOKAHEAD * 2 + 1] == -1234);
        /* An isolated peak is approached by a ramp, not a step. */
        int16_t lone[COUNT * 2];
        for (unsigned i = 0; i < COUNT * 2; ++i)
            lone[i] = i / 2 == 2000 ? 32766 : 10000;
        iptv_audio_normalizer_reset(&a);
        iptv_audio_normalizer_process(&a, lone, COUNT, preset);
        const unsigned peak = (2000 + IPTV_NORMALIZE_LOOKAHEAD) * 2;
        assert(lone[peak - 60] == 10000 && lone[peak - 2] < 10000 * 0.95);
        for (unsigned j = 1; j < 30; ++j)
            assert(lone[peak - 2 * j] <= lone[peak - 2 * j - 2] &&
                   lone[peak - 2 * j - 2] - lone[peak - 2 * j] <= 43);
    }
    /* Louder <-> Speaker boost keeps the look-ahead: no inserted silence, same output pre-meter. */
    iptv_audio_normalizer_t a, b;
    iptv_audio_normalizer_reset(&a);
    iptv_audio_normalizer_reset(&b);
    memcpy(whole, source, sizeof(source));
    memcpy(split, source, sizeof(source));
    iptv_audio_normalizer_process(&a, whole, COUNT, IPTV_NORMALIZE_LOUDER);
    iptv_audio_normalizer_process(&b, split, COUNT / 2, IPTV_NORMALIZE_LOUDER);
    iptv_audio_normalizer_process(&b, split + COUNT, COUNT / 2, IPTV_NORMALIZE_SPEAKER);
    assert(memcmp(whole, split, sizeof(whole)) == 0 && b.enabled == IPTV_NORMALIZE_SPEAKER);
}

/* A quiet-to-loud step: louder presets turn down at 24 dB/s, Standard at 12 dB/s. */
static void fall_rate_checks(void)
{
    double drop[2];
    const int presets[2] = {IPTV_NORMALIZE_STANDARD, IPTV_NORMALIZE_LOUDER};
    for (unsigned p = 0; p < 2; ++p)
    {
        static iptv_audio_normalizer_t n;
        iptv_audio_normalizer_reset(&n);
        int16_t pcm[FRAMES * 2];
        double before = 0.0;
        for (unsigned at = 0; at < 14 * 48000; at += FRAMES)
        {
            if (at == 12 * 48000)
                before = n.gain_db;
            tone(pcm, at, at < 12 * 48000 ? 2000.0 : 20000.0);
            iptv_audio_normalizer_process(&n, pcm, FRAMES, presets[p]);
            if (at + FRAMES == 12 * 48000 + 19200) /* 0.4 s after the step. */
                drop[p] = before - n.gain_db;
        }
    }
    /* The first loud window completes after 0.1 s; both fall at their full rate after that. */
    assert(fabs(drop[0] - 12.0 * 0.3) < 0.2);
    assert(fabs(drop[1] - 24.0 * 0.3) < 0.4);
}

/* Pulse-like 80 Hz voice (speech crest), decaying kicks, short clicks and a bass note:
 * about -24 LUFS with ~0 dBFS peaks. */
static int16_t program(unsigned i)
{
    const double t = i / 48000.0, beat = fmod(t, 0.5), bar = fmod(t, 2.0);
    double voice = 0.0;
    for (unsigned h = 1; h <= 50; ++h)
        voice += cos(2 * PI * 80 * h * t);
    double x = 0.0075 * (0.9 + 0.1 * sin(2 * PI * 4 * t)) * voice;
    x += 0.2 * exp(-beat / 0.03) * sin(2 * PI * 55 * beat);
    if (fabs(beat - 0.25) < 0.00004)
        x += i % 3 ? 0.95 : -0.95;
    if (bar >= 1.8)
        x += 0.05 * sin(2 * PI * 40 * (bar - 1.8));
    return (int16_t)lrint(32767 * fmax(-1.0, fmin(1.0, x)));
}

static void speaker_program_checks(void)
{
    static iptv_audio_normalizer_t n;
    iptv_audio_normalizer_reset(&n);
    unsigned blocks = 0, limited = 0;
    int16_t pcm[FRAMES * 2];
    for (unsigned at = 0; at < 20 * 48000; at += FRAMES)
    {
        for (unsigned i = 0; i < FRAMES; ++i)
            pcm[i * 2] = pcm[i * 2 + 1] = program(at + i);
        const uint64_t before = n.limited_blocks;
        iptv_audio_normalizer_process(&n, pcm, FRAMES, IPTV_NORMALIZE_SPEAKER);
        for (unsigned j = 0; j < FRAMES * 2; ++j)
            assert(abs(pcm[j]) <= 29203);
        if (at < 6 * 48000)
            continue;
        /* Warmed up: the boost is applied and a peak sits in the hold nearly every block. */
        assert(n.meter_valid && n.gain_db > 6.0);
        ++blocks;
        limited += n.limited_blocks != before;
    }
    assert(limited * 100 >= blocks * 95);
    assert(n.loudness_lufs > -26.0 && n.loudness_lufs < -22.0);
}

/* 5.1 film: centre dialogue near -24 LUFS, near-full-scale LFE bass well over the ceiling once
 * boosted. The limiter must not follow the bass waveform. */
static void bass_wobble_checks(void)
{
    enum
    {
        CH = 6,
        SECONDS = 14
    };
    static int16_t source[SECONDS * 48000 * CH], output[SECONDS * 48000 * CH];
    const double frequencies[] = {40.0, 60.0};
    for (unsigned f = 0; f < 2; ++f)
    {
        static iptv_audio_normalizer_t n;
        iptv_audio_normalizer_reset(&n);
        memset(source, 0, sizeof(source));
        for (unsigned i = 0; i < SECONDS * 48000; ++i)
        {
            source[i * CH + 2] = (int16_t)lrint(3165 * sin(2 * PI * 1000 * i / 48000.0));
            source[i * CH + 3] = (int16_t)lrint(29000 * sin(2 * PI * frequencies[f] * i / 48000.0));
        }
        memcpy(output, source, sizeof(source));
        for (unsigned at = 0; at < SECONDS * 48000; at += FRAMES)
        {
            const uint64_t before = n.limited_blocks;
            iptv_audio_normalizer_process_channels(&n, output + at * CH, FRAMES, CH,
                                                   IPTV_NORMALIZE_SPEAKER);
            if (at >= 10 * 48000)
                assert(n.meter_valid && n.gain_db > 8.0 && n.limited_blocks == before + 1);
        }
        for (unsigned i = 0; i < SECONDS * 48000 * CH; ++i)
            assert(abs(output[i]) <= 29203);
        /* Gain = output / delayed input on the LFE; its spread within each cycle is the wobble. */
        const unsigned period = (unsigned)lrint(48000 / frequencies[f]);
        double worst = 0.0;
        for (unsigned start = 10 * 48000; start + period <= SECONDS * 48000; start += period)
        {
            double low = 1e9, high = -1e9;
            for (unsigned i = start; i < start + period; ++i)
            {
                const int in = source[(i - IPTV_NORMALIZE_LOOKAHEAD) * CH + 3];
                if (abs(in) < 8000)
                    continue;
                const double db = 20.0 * log10((double)output[i * CH + 3] / in);
                low = fmin(low, db);
                high = fmax(high, db);
            }
            worst = fmax(worst, high - low);
        }
        printf("LFE %.0f Hz at Speaker boost: gain wobble %.4f dB per cycle\n", frequencies[f],
               worst);
        assert(worst < 0.1);
    }
}

int main(void)
{
    preset_checks();
    fall_rate_checks();
    speaker_program_checks();
    bass_wobble_checks();
    surround_checks();
    iptv_audio_normalizer_t n;
    int16_t pcm[FRAMES * 2], original[FRAMES * 2];
    iptv_audio_normalizer_reset(&n);
    for (unsigned i = 0; i < FRAMES * 2; ++i)
        original[i] = pcm[i] = i % 2 ? INT16_MIN : INT16_MAX;
    iptv_audio_normalizer_process(&n, pcm, FRAMES, 0);
    assert(memcmp(pcm, original, sizeof(pcm)) == 0);

    /* Silence and tiny background levels must not train an upward gain. */
    memset(pcm, 0, sizeof(pcm));
    for (unsigned i = 0; i < 3000; ++i)
        iptv_audio_normalizer_process(&n, pcm, FRAMES, 1);
    assert(n.gain_db == 0.0 && !n.meter_valid);
    advance(&n, 5.0, 10);
    assert(n.gain_db == 0.0 && !n.meter_valid);

    /* A sustained quiet program gets a capped gradual boost. */
    iptv_audio_normalizer_reset(&n);
    advance(&n, 200.0, 12);
    assert(n.meter_valid && n.gain_db > 17.9);
    const double acquired = n.gain_db;
    memset(pcm, 0, sizeof(pcm));
    iptv_audio_normalizer_process(&n, pcm, FRAMES, 1);
    assert(n.gain_db < acquired);
    for (unsigned i = 0; i < FRAMES * 2; ++i)
        assert(pcm[i] == 0);

    /* Sudden loud transients after boosting must stay within the ceiling.
     * Both channels share the limiter, preserving the stereo level ratio. */
    for (unsigned i = 0; i < FRAMES; ++i)
    {
        pcm[i * 2] = i % 2 ? INT16_MIN : INT16_MAX;
        pcm[i * 2 + 1] = (int16_t)(pcm[i * 2] / 2);
    }
    iptv_audio_normalizer_process(&n, pcm, FRAMES, 1);
    assert(n.limited_blocks > 0);
    for (unsigned i = 0; i < FRAMES; ++i)
    {
        assert(pcm[i * 2] >= -29203 && pcm[i * 2] <= 29203);
        assert(abs((int)pcm[i * 2] - 2 * (int)pcm[i * 2 + 1]) <= 2);
    }
    advance(&n, 20000.0, 12);
    assert(n.gain_db < 0.0);

    /* Disable is immediately transparent, and re-enable cannot inherit boost. */
    memcpy(pcm, original, sizeof(pcm));
    iptv_audio_normalizer_process(&n, pcm, FRAMES, 0);
    assert(memcmp(pcm, original, sizeof(pcm)) == 0 && n.gain_db == 0.0);
    memset(pcm, 0, sizeof(pcm));
    iptv_audio_normalizer_process(&n, pcm, FRAMES, 1);
    assert(n.gain_db == 0.0 && !n.meter_valid);
    iptv_audio_normalizer_reset(&n);
    assert(n.window_count == 0 && n.limiter_gain == 1.0 && !n.enabled);
    puts("Audio normalization behavioral tests passed.");
    return 0;
}
