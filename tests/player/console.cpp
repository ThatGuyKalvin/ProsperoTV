// ProsperoTV - A stand-in PlayStation 5 for the player tests: decoder, sound, display, clock.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Where this deliberately does less than a console:
//   - the video decoder does not decode. It reads each access unit's headers (FFmpeg's parser),
//     holds pictures back as a real one does, and hands them out in display order. A picture's
//     buffer holds only its timestamp, which the display checks.
//   - the sound decoder gives silence of the right length, and the sound port only takes time.
//   - the display flips at 60 Hz and draws nothing.
#include "console.h"

#include "iptv_native_agc_present.h"
#include "tv_paths.h"
#include "tv_tuning.h"
#include "update_kit/console_curl.h"

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <pthread.h>
#include <set>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

extern "C"
{
#include <libavcodec/avcodec.h>
    int __real_clock_gettime(clockid_t clock, timespec *now);
}

namespace
{

std::uint64_t RealMicroseconds()
{
    timespec now{};
    __real_clock_gettime(CLOCK_MONOTONIC, &now);
    return static_cast<std::uint64_t>(now.tv_sec) * 1000000u +
           static_cast<std::uint64_t>(now.tv_nsec) / 1000u;
}

struct State
{
    std::vector<console::Unit> units;
    std::vector<console::Picture> pictures;
    std::vector<console::Sound> sounds;
    std::vector<std::string> violations, log;
    console::Held held;
    std::deque<iptv_input_event_t> input;
    std::int32_t fail_decode = 0;
    unsigned decoders = 0;
};
std::mutex g_mutex;
State g_state;

void Violation(const std::string &text)
{
    const std::lock_guard lock(g_mutex);
    g_state.violations.push_back(text);
}

void AddLog(const char *line)
{
    std::string text(line ? line : "");
    while (!text.empty() && text.back() == '\n')
        text.pop_back();
    const std::lock_guard lock(g_mutex);
    g_state.log.push_back(std::to_string(console::Now() / 1000u) + " " + text);
}

template <typename Member> void Hold(Member member, int change)
{
    const std::lock_guard lock(g_mutex);
    g_state.held.*member += change;
    if (g_state.held.*member < 0)
        g_state.violations.push_back("something was released twice");
}

} // namespace

namespace console
{

double Speed()
{
    static const double speed = []
    {
        const char *text = std::getenv("PLAYER_TEST_SPEED");
        const double value = text ? std::atof(text) : 0;
        return value >= 0.1 && value <= 50 ? value : 5.0;
    }();
    return speed;
}

std::uint64_t Now()
{
    static const std::uint64_t started = RealMicroseconds();
    // Never near zero: the player reads 0 as "no time".
    return 1000000000u +
           static_cast<std::uint64_t>(static_cast<double>(RealMicroseconds() - started) * Speed());
}

void SleepUntil(std::uint64_t console_us)
{
    for (auto now = Now(); now < console_us; now = Now())
    {
        const auto left =
            static_cast<std::uint64_t>(static_cast<double>(console_us - now) * 1000.0 / Speed()) +
            1u;
        const timespec wait{static_cast<time_t>(left / 1000000000u),
                            static_cast<long>(left % 1000000000u)};
        nanosleep(&wait, nullptr);
    }
}

void Reset()
{
    const std::lock_guard lock(g_mutex);
    g_state = {};
}
std::vector<Unit> Units()
{
    const std::lock_guard lock(g_mutex);
    return g_state.units;
}
std::vector<Picture> Pictures()
{
    const std::lock_guard lock(g_mutex);
    return g_state.pictures;
}
std::vector<Sound> Sounds()
{
    const std::lock_guard lock(g_mutex);
    return g_state.sounds;
}
std::size_t PictureCount()
{
    const std::lock_guard lock(g_mutex);
    return g_state.pictures.size();
}
Picture LastPicture()
{
    const std::lock_guard lock(g_mutex);
    return g_state.pictures.empty() ? Picture{} : g_state.pictures.back();
}
Held Resources()
{
    const std::lock_guard lock(g_mutex);
    return g_state.held;
}
std::vector<std::string> Violations()
{
    const std::lock_guard lock(g_mutex);
    return g_state.violations;
}
std::vector<std::string> Log()
{
    const std::lock_guard lock(g_mutex);
    return g_state.log;
}
bool Logged(const std::string &text)
{
    const std::lock_guard lock(g_mutex);
    return std::any_of(g_state.log.begin(), g_state.log.end(),
                       [&](const auto &line) { return line.find(text) != std::string::npos; });
}
void FailNextDecode(std::int32_t result)
{
    const std::lock_guard lock(g_mutex);
    g_state.fail_decode = result;
}
void Press(iptv_input_action_t action)
{
    const std::lock_guard lock(g_mutex);
    g_state.input.push_back({action, true});
    g_state.input.push_back({action, false});
}
std::string DataFile(const std::string &name)
{
    return "build/player-tests/run-" + std::to_string(getpid()) + "-" + name;
}

} // namespace console

// ---- the kernel ----

// Every object of the test program reads this clock instead of the PC's (ld --wrap).
extern "C" int __wrap_clock_gettime(clockid_t clock, timespec *now)
{
    if (clock != CLOCK_MONOTONIC)
        return __real_clock_gettime(clock, now);
    const auto microseconds = console::Now();
    now->tv_sec = static_cast<time_t>(microseconds / 1000000u);
    now->tv_nsec = static_cast<long>(microseconds % 1000000u) * 1000;
    return 0;
}

extern "C" int sceKernelUsleep(std::uint32_t microseconds)
{
    console::SleepUntil(console::Now() + microseconds);
    return 0;
}

extern "C" int scePthreadCreate(void **thread, const void *, void *(*entry)(void *), void *argument,
                                const char *)
{
    auto *created = new pthread_t;
    if (const int result = pthread_create(created, nullptr, entry, argument))
    {
        delete created;
        return result;
    }
    *thread = created;
    Hold(&console::Held::threads, 1);
    return 0;
}

extern "C" int scePthreadJoin(void *thread, void **result)
{
    auto *joined = static_cast<pthread_t *>(thread);
    const int status = pthread_join(*joined, result);
    delete joined;
    Hold(&console::Held::threads, -1);
    return status;
}

extern "C" int sceKernelSendNotificationRequest(std::uint32_t, void *, std::size_t, int)
{
    Violation("the released player shows no system notifications");
    return 0;
}

extern "C" int sceNetPoolCreate(const char *, int, int)
{
    Hold(&console::Held::network_pools, 1);
    return 1;
}
extern "C" int sceNetPoolDestroy(int)
{
    Hold(&console::Held::network_pools, -1);
    return 0;
}

extern "C" int sceKernelDebugOutText(int, const char *text)
{
    AddLog(text);
    return 0;
}

extern "C" std::int64_t sceKernelGetDirectMemorySize()
{
    return INT64_C(8) << 30;
}

extern "C" std::int32_t sceKernelAllocateDirectMemory(std::int64_t, std::int64_t,
                                                      std::size_t length, std::size_t alignment,
                                                      int, std::int64_t *start)
{
    static std::atomic<std::int64_t> next{0x4000};
    if (!length || length % 0x4000u || alignment != 0x4000u)
        return -1;
    *start = next.fetch_add(static_cast<std::int64_t>(length));
    Hold(&console::Held::direct_memory, 1);
    return 0;
}

extern "C" std::int32_t sceKernelReleaseDirectMemory(std::int64_t, std::size_t)
{
    Hold(&console::Held::direct_memory, -1);
    return 0;
}

namespace
{
std::int32_t Map(void **address, std::size_t length)
{
    void *mapped =
        mmap(nullptr, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mapped == MAP_FAILED)
        return -1;
    *address = mapped;
    Hold(&console::Held::mappings, 1);
    return 0;
}
} // namespace

extern "C" std::int32_t sceKernelMapDirectMemory(void **address, std::size_t length, int, int,
                                                 std::int64_t, std::size_t)
{
    return Map(address, length);
}
extern "C" std::int32_t sceKernelMapNamedFlexibleMemory(void **address, std::size_t length, int,
                                                        int, const char *)
{
    return Map(address, length);
}
extern "C" std::int32_t sceKernelAvailableFlexibleMemorySize(std::size_t *bytes)
{
    *bytes = std::size_t{256} << 20;
    return 0;
}
extern "C" std::int32_t sceKernelReleaseFlexibleMemory(void *, std::size_t)
{
    return 0; // the backend unmaps it next
}
extern "C" std::int32_t sceKernelVirtualQuery(void *, int, void *, std::size_t)
{
    return 0;
}
extern "C" std::int32_t sceKernelMunmap(void *address, std::size_t length)
{
    Hold(&console::Held::mappings, -1);
    return munmap(address, length);
}
extern "C" std::int32_t sceSysmoduleLoadModule(std::uint32_t)
{
    Hold(&console::Held::modules, 1);
    return 0;
}
extern "C" std::int32_t sceSysmoduleUnloadModule(std::uint32_t)
{
    Hold(&console::Held::modules, -1);
    return 0;
}

// ---- the video decoder. The structures are the ones src/iptv_native_backend.c declares. ----

namespace
{

struct DecoderConfig
{
    std::uint64_t size;
    std::uint32_t resource_type, codec_type, profile, max_level;
    std::int32_t max_width, max_height, max_dpb_frames;
    std::uint32_t pipeline_depth;
    std::uint64_t compute_queue, cpu_affinity;
    std::int32_t cpu_priority;
    std::uint8_t optimize_progressive, check_memory_type, reserved0, reserved1;
    void *extra_config;
};
struct DecoderMemory
{
    std::uint64_t size, cpu_size;
    void *cpu;
    std::uint64_t gpu_size;
    void *gpu;
    std::uint64_t cpu_gpu_size;
    void *cpu_gpu;
    std::uint64_t max_frame_size;
    std::uint32_t frame_alignment, reserved;
};
struct ComputeMemory
{
    std::uint64_t size, cpu_gpu_size;
    void *cpu_gpu;
};
struct DecoderInput
{
    std::uint64_t size;
    void *unit;
    std::uint64_t unit_size, pts, dts, attached;
};
struct DecoderFrame
{
    std::uint64_t size;
    void *buffer;
    std::uint64_t buffer_size;
    std::uint32_t accepted, reserved;
};
struct DecoderOutput
{
    std::uint64_t size;
    std::uint8_t valid, error, picture_count, padding;
    std::uint32_t codec, width, pitch, height, reserved;
    void *buffer;
    std::uint64_t buffer_size;
    std::uint32_t frame_format, pitch_bytes;
};
static_assert(sizeof(DecoderConfig) == 72 && sizeof(DecoderMemory) == 72 &&
              sizeof(ComputeMemory) == 24 && sizeof(DecoderInput) == 48 &&
              sizeof(DecoderFrame) == 32 && sizeof(DecoderOutput) == 56);

// What a decoded picture's buffer holds.
struct Stamp
{
    std::uint64_t pts_us = 0;
    unsigned decoder = 0, run = 0;
};

constexpr std::uint32_t kAvc = 1, kHevc = 0x000ee049;
// "The channel did not provide a valid video sequence": nothing to start from.
constexpr std::uint32_t kNoSequence = 0x811D0303;
// Pictures the decoder keeps back to put them in display order.
constexpr std::size_t kHeldPictures = 3;

struct Decoder
{
    unsigned number = 0, run = 0;
    std::uint32_t codec = 0;
    unsigned width = 0, height = 0;
    bool started = false;
    std::multiset<std::uint64_t> pictures;
    AVCodecContext *context = nullptr;
    AVCodecParserContext *parser = nullptr;

    void open_parser()
    {
        close_parser();
        const auto id = codec == kAvc    ? AV_CODEC_ID_H264
                        : codec == kHevc ? AV_CODEC_ID_HEVC
                                         : AV_CODEC_ID_NONE;
        if (id == AV_CODEC_ID_NONE)
            return;
        parser = av_parser_init(id);
        context = avcodec_alloc_context3(avcodec_find_decoder(id));
        if (parser)
            parser->flags |= PARSER_FLAG_COMPLETE_FRAMES;
    }
    void close_parser()
    {
        if (parser)
            av_parser_close(parser);
        parser = nullptr;
        avcodec_free_context(&context);
    }
};

std::uint32_t Pitch(std::uint32_t width)
{
    return (width + 255u) & ~255u;
}

std::int32_t HandOut(Decoder &decoder, DecoderFrame *frame, DecoderOutput *output)
{
    const auto pts = *decoder.pictures.begin();
    decoder.pictures.erase(decoder.pictures.begin());
    const std::uint64_t bytes =
        std::uint64_t{Pitch(decoder.width)} * (decoder.height + (decoder.height + 1u) / 2u);
    if (bytes > frame->buffer_size)
        return -1;
    const Stamp stamp{pts, decoder.number, decoder.run};
    std::memcpy(frame->buffer, &stamp, sizeof(stamp));
    output->valid = 1;
    output->picture_count = 1;
    output->codec = decoder.codec;
    output->width = decoder.width;
    output->height = decoder.height;
    output->pitch = output->pitch_bytes = Pitch(decoder.width);
    output->buffer = frame->buffer;
    output->buffer_size = bytes;
    return 0;
}

} // namespace

extern "C" std::int32_t sceVideodec2QueryComputeMemoryInfo(ComputeMemory *memory)
{
    memory->cpu_gpu_size = 0x4000;
    return 0;
}
extern "C" std::int32_t sceVideodec2AllocateComputeQueue(const void *, const ComputeMemory *,
                                                         void **queue)
{
    static int queue_storage;
    *queue = &queue_storage;
    Hold(&console::Held::compute_queues, 1);
    return 0;
}
extern "C" std::int32_t sceVideodec2ReleaseComputeQueue(void *)
{
    Hold(&console::Held::compute_queues, -1);
    return 0;
}
extern "C" std::int32_t sceVideodec2QueryDecoderMemoryInfo(const DecoderConfig *config,
                                                           DecoderMemory *memory)
{
    memory->cpu_size = memory->gpu_size = memory->cpu_gpu_size = 0x4000;
    memory->max_frame_size = std::uint64_t{Pitch(static_cast<std::uint32_t>(config->max_width))} *
                             static_cast<std::uint32_t>(config->max_height) * 3u / 2u;
    if (config->codec_type == kHevc)
        memory->max_frame_size *= 2u; // Main10
    return 0;
}
extern "C" std::int32_t sceVideodec2CreateDecoder(const DecoderConfig *config,
                                                  const DecoderMemory *, void **created)
{
    auto *decoder = new Decoder;
    decoder->codec = config->codec_type;
    decoder->width = static_cast<unsigned>(config->max_width);
    decoder->height = static_cast<unsigned>(config->max_height);
    decoder->open_parser();
    {
        const std::lock_guard lock(g_mutex);
        decoder->number = ++g_state.decoders;
        if (g_state.held.video_decoders)
            g_state.violations.push_back("two video decoders were open at once");
    }
    Hold(&console::Held::video_decoders, 1);
    *created = decoder;
    return 0;
}
extern "C" std::int32_t sceVideodec2DeleteDecoder(void *handle)
{
    auto *decoder = static_cast<Decoder *>(handle);
    decoder->close_parser();
    delete decoder;
    Hold(&console::Held::video_decoders, -1);
    return 0;
}
extern "C" std::int32_t sceVideodec2Reset(void *handle)
{
    auto &decoder = *static_cast<Decoder *>(handle);
    decoder.pictures.clear();
    decoder.started = false;
    decoder.open_parser();
    ++decoder.run;
    return 0;
}
extern "C" std::int32_t sceVideodec2Decode(void *handle, DecoderInput *input, DecoderFrame *frame,
                                           DecoderOutput *output)
{
    auto &decoder = *static_cast<Decoder *>(handle);
    const auto *bytes = static_cast<const std::uint8_t *>(input->unit);
    console::Unit unit;
    unit.decoder = decoder.number;
    unit.run = decoder.run;
    unit.pts_us = input->pts;
    unit.hash = UINT64_C(14695981039346656037);
    for (std::uint64_t i = 0; i < input->unit_size; ++i)
        unit.hash = (unit.hash ^ bytes[i]) * UINT64_C(1099511628211);
    if (decoder.parser)
    {
        // FFmpeg reads a little past the end of what it parses.
        std::vector<std::uint8_t> padded(input->unit_size + AV_INPUT_BUFFER_PADDING_SIZE);
        std::memcpy(padded.data(), bytes, input->unit_size);
        std::uint8_t *data = nullptr;
        int size = 0;
        (void)av_parser_parse2(decoder.parser, decoder.context, &data, &size, padded.data(),
                               static_cast<int>(input->unit_size), AV_NOPTS_VALUE, AV_NOPTS_VALUE,
                               0);
        unit.keyframe = decoder.parser->key_frame == 1;
        if (decoder.parser->coded_width > 0)
        {
            decoder.width = static_cast<unsigned>(decoder.parser->coded_width);
            decoder.height = static_cast<unsigned>(decoder.parser->coded_height);
        }
    }
    else
        unit.keyframe = !decoder.started; // VP9 is taken as it comes
    unit.width = decoder.width;
    unit.height = decoder.height;
    std::int32_t failure = 0;
    {
        const std::lock_guard lock(g_mutex);
        std::swap(failure, g_state.fail_decode);
        g_state.units.push_back(unit);
        if (!decoder.started && !unit.keyframe)
        {
            g_state.violations.push_back("the decoder was started without a keyframe, at " +
                                         std::to_string(unit.pts_us) + " us");
            failure = static_cast<std::int32_t>(kNoSequence);
        }
    }
    if (failure)
        return failure;
    decoder.started = true;
    frame->accepted = 1;
    decoder.pictures.insert(input->pts);
    return decoder.pictures.size() > (decoder.parser ? kHeldPictures : 0u)
               ? HandOut(decoder, frame, output)
               : 0;
}
extern "C" std::int32_t sceVideodec2Flush(void *handle, DecoderFrame *frame, DecoderOutput *output)
{
    auto &decoder = *static_cast<Decoder *>(handle);
    return decoder.pictures.empty() ? 0 : HandOut(decoder, frame, output);
}

// ---- the sound: silence that takes as long as the sound would ----

namespace
{
struct AudioUnit
{
    std::uint32_t size;
    void *address;
    std::uint32_t length;
};
struct AudioInfo
{
    std::uint32_t size, sampling_frequency, channel_count, he_aac;
    std::int32_t result;
};
struct AudioControl
{
    void *param;
    AudioInfo *stream_info;
    AudioUnit *au_info, *pcm_item;
};
constexpr double kGrainMicroseconds = 256.0 * 1000000.0 / 48000.0;
double g_sound_end = 0; // console clock; used by the one thread that owns the port
} // namespace

extern "C" int sceAudiodecInitLibrary(std::uint32_t)
{
    return 0;
}
extern "C" int sceAudiodecTermLibrary(std::uint32_t)
{
    return 0;
}
extern "C" int sceAudiodecCreateDecoder(AudioControl *, std::uint32_t)
{
    Hold(&console::Held::sound_decoders, 1);
    return 1;
}
extern "C" int sceAudiodecDeleteDecoder(int)
{
    Hold(&console::Held::sound_decoders, -1);
    return 0;
}
extern "C" int sceAudiodecDecode(int, AudioControl *control)
{
    static constexpr std::uint32_t kRates[] = {96000, 88200, 64000, 48000, 44100, 32000, 24000,
                                               22050, 16000, 12000, 11025, 8000,  7350};
    const auto *adts = static_cast<const std::uint8_t *>(control->au_info->address);
    const unsigned rate = (adts[2] >> 2) & 15u;
    const unsigned channels = ((adts[2] & 1u) << 2) | (adts[3] >> 6);
    if (rate >= std::size(kRates) || channels < 1 || channels > 2)
        return -1;
    const std::uint32_t bytes = 1024u * channels * 2u;
    if (control->pcm_item->length < bytes)
        return -1;
    std::memset(control->pcm_item->address, 0, bytes);
    control->pcm_item->length = bytes;
    control->stream_info->sampling_frequency = kRates[rate];
    control->stream_info->channel_count = channels;
    const std::lock_guard lock(g_mutex);
    g_state.sounds.push_back({channels, console::Now()});
    return 0;
}
extern "C" int sceAudioOutInit()
{
    return 0;
}
extern "C" int sceAudioOutOpen(int, int, int, std::uint32_t, std::uint32_t, std::uint32_t)
{
    Hold(&console::Held::sound_ports, 1);
    g_sound_end = 0;
    return 1;
}
extern "C" int sceAudioOutClose(int)
{
    Hold(&console::Held::sound_ports, -1);
    return 0;
}
extern "C" int sceAudioOutSetVolume(int, int, const int *)
{
    return 0;
}
// Returns once the block before this one has played; without a block, once all have.
extern "C" int sceAudioOutOutput(int, const void *samples)
{
    // A console's port runs on its own. Here a busy PC can be late with a block, which must not
    // slow the film down: only a real gap, such as a pause, starts the port's time anew.
    constexpr double kGap = 200000;
    if (const auto now = static_cast<double>(console::Now()); g_sound_end < now - kGap)
        g_sound_end = now;
    console::SleepUntil(static_cast<std::uint64_t>(g_sound_end));
    if (samples)
        g_sound_end += kGrainMicroseconds;
    return 0;
}

// ---- the display ----

namespace
{
constexpr std::uint64_t kRefreshMicroseconds = 16667;
struct Display
{
    std::mutex mutex;
    bool ready = false, hold = false, pending = false, cancelled = false;
    bool loading = false, tuning = false;
    Stamp picture;
    std::uint64_t last_flip = 0;
} g_display;

void CloseDisplay()
{
    if (g_display.ready)
        Hold(&console::Held::displays, -1);
    g_display.ready = g_display.pending = false;
}
} // namespace

void console::ShowTuningScreen()
{
    const std::lock_guard lock(g_display.mutex);
    g_display.tuning = true;
}

extern "C" int tv_tuning_active()
{
    const std::lock_guard lock(g_display.mutex);
    return g_display.tuning;
}
extern "C" void tv_tuning_stage(float, float)
{
}
extern "C" std::int32_t iptv_native_agc_loading_start()
{
    const std::lock_guard lock(g_display.mutex);
    if (g_display.loading || (g_display.hold && g_display.ready))
        return 0;
    g_display.loading = true;
    g_display.cancelled = false;
    return 0;
}
extern "C" void iptv_native_agc_loading_stop()
{
    const std::lock_guard lock(g_display.mutex);
    g_display.loading = false;
}
extern "C" void iptv_native_agc_loading_finish()
{
    const std::lock_guard lock(g_display.mutex);
    if (!g_display.loading || !g_display.tuning)
        return;
    g_display.loading = g_display.tuning = false;
    CloseDisplay();
}
extern "C" void iptv_native_agc_hold_frame(int hold)
{
    const std::lock_guard lock(g_display.mutex);
    g_display.hold = hold != 0;
}
extern "C" void iptv_native_agc_set_overlay_enabled(int)
{
}
extern "C" int iptv_native_agc_hdr_active()
{
    return 0;
}
extern "C" void iptv_native_agc_last_startup_us(std::uint32_t steps[5])
{
    std::fill(steps, steps + 5, 0u);
}
extern "C" std::uint64_t iptv_native_agc_last_flip_us()
{
    const std::lock_guard lock(g_display.mutex);
    return g_display.last_flip;
}
extern "C" void iptv_native_agc_present_set_cancelled(int cancelled)
{
    const std::lock_guard lock(g_display.mutex);
    g_display.cancelled = cancelled != 0;
}
extern "C" std::int32_t
iptv_native_agc_present_yuv_deferred(const void *source, std::size_t source_bytes,
                                     std::uint32_t pitch, std::uint32_t surface_height,
                                     std::uint32_t visible_width, std::uint32_t visible_height,
                                     std::uint32_t, const iptv_native_video_overlay_t *overlay)
{
    if (!source || source_bytes < sizeof(Stamp) || visible_width > pitch ||
        visible_height > surface_height)
        return -1;
    Stamp stamp;
    std::memcpy(&stamp, source, sizeof(stamp));
    if (stamp.pts_us != overlay->pts_us)
        Violation("the picture of " + std::to_string(stamp.pts_us) + " us was shown as " +
                  std::to_string(overlay->pts_us) + " us");
    const std::lock_guard lock(g_display.mutex);
    if (g_display.cancelled)
        return -125;
    if (g_display.pending)
        return -8;
    if (g_display.loading)
        Violation("a picture was shown over the loading screen");
    if (!g_display.ready)
        Hold(&console::Held::displays, 1);
    g_display.ready = g_display.pending = true;
    g_display.picture = stamp;
    return 0;
}
extern "C" std::int32_t iptv_native_agc_present_finish_frame()
{
    std::uint64_t flip = 0;
    {
        const std::lock_guard lock(g_display.mutex);
        if (!g_display.pending)
            return 0;
        flip = (console::Now() / kRefreshMicroseconds + 1u) * kRefreshMicroseconds;
    }
    console::SleepUntil(flip);
    const std::lock_guard display(g_display.mutex);
    g_display.pending = false;
    g_display.last_flip = flip;
    const std::lock_guard lock(g_mutex);
    const auto &[pts, decoder, run] = g_display.picture;
    if (g_state.pictures.empty() || g_state.pictures.back().pts_us != pts ||
        g_state.pictures.back().decoder != decoder || g_state.pictures.back().run != run)
        g_state.pictures.push_back({pts, flip, decoder, run});
    return 0;
}
extern "C" std::int32_t iptv_native_agc_present_drain()
{
    return iptv_native_agc_present_finish_frame();
}
extern "C" std::int32_t iptv_native_agc_show_buffering()
{
    return 0;
}
extern "C" std::int32_t iptv_native_agc_present_shutdown()
{
    iptv_native_agc_loading_stop();
    (void)iptv_native_agc_present_finish_frame();
    const std::lock_guard lock(g_display.mutex);
    if (!g_display.hold)
        CloseDisplay();
    g_display.cancelled = false;
    return 0;
}

// ---- the controller ----

extern "C" bool iptv_input_init()
{
    return true;
}
extern "C" void iptv_input_poll()
{
}
extern "C" bool iptv_input_next(iptv_input_event_t *event)
{
    const std::lock_guard lock(g_mutex);
    if (g_state.input.empty())
        return false;
    *event = g_state.input.front();
    g_state.input.pop_front();
    return true;
}
extern "C" bool iptv_input_pressed(iptv_input_action_t)
{
    return false;
}
extern "C" void iptv_input_shutdown()
{
}

// ---- the app around the player ----

extern "C" int tv_diag_enabled()
{
    return 1;
}
extern "C" void tv_diag_line(const char *line)
{
    AddLog(line);
}
extern "C" const char *tv_data_file(const char *name)
{
    // Called before main and the pointers are kept for good.
    static auto &files = *new std::map<std::string, std::string>;
    auto &path = files[name];
    if (path.empty())
        path = console::DataFile(name);
    return path.c_str();
}
extern "C" void console_curl_setup(CURL *easy)
{
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(easy, CURLOPT_PROXY, ""); // never through the PC's proxy
}
extern "C" int console_curl_nonblocking(int)
{
    return 0; // libcurl does it itself on a PC
}
