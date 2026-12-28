/* ProsperoTV - Controller and TV remote input tests against a fake pad library.
 * Copyright (C) 2026 ThatGuyKalvin
 * SPDX-License-Identifier: GPL-3.0-or-later */

// Runs the shipped src/iptv_input.c and src/iptv_tv_remote.c. Only the console's own
// functions, the phone remote and the clock are fakes; tools/run-input-tests.sh points
// clock_gettime at the one below.

#include "iptv_input.h"
#include "iptv_remote.h"
#include "iptv_tv_remote.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <deque>
#include <initializer_list>
#include <string>
#include <vector>

namespace
{
constexpr std::size_t kSampleSize = 120;
constexpr std::size_t kBatch = 64;
constexpr std::int32_t kUser = 0x1234;
constexpr std::int32_t kPadHandle = 7;
constexpr std::int32_t kTvHandle = 9;
constexpr std::int32_t kPadError = static_cast<std::int32_t>(0x80920001U);

constexpr std::uint32_t kOptions = 0x00000008;
constexpr std::uint32_t kUp = 0x00000010;
constexpr std::uint32_t kRight = 0x00000020;
constexpr std::uint32_t kDown = 0x00000040;
constexpr std::uint32_t kLeft = 0x00000080;
constexpr std::uint32_t kL2 = 0x00000100;
constexpr std::uint32_t kR2 = 0x00000200;
constexpr std::uint32_t kL1 = 0x00000400;
constexpr std::uint32_t kR1 = 0x00000800;
constexpr std::uint32_t kTriangle = 0x00001000;
constexpr std::uint32_t kCircle = 0x00002000;
constexpr std::uint32_t kCross = 0x00004000;
constexpr std::uint32_t kSquare = 0x00008000;
constexpr std::uint32_t kTouchpad = 0x00100000;
constexpr std::uint32_t kIntercepted = 0x80000000;

using Sample = std::array<unsigned char, kSampleSize>;

struct FakeConsole
{
    std::uint64_t now_ms = 1000;
    int user_initialize = 0;
    int initial_user = 0;
    int pad_init = 0;
    int pad_open = kPadHandle;
    int tv_open = kTvHandle;
    int pad_read_error = 0;
    int tv_read_error = 0;
    int pad_read_count = 0; // When set, the count reported whatever was written.
    int status_result = 0;
    bool overlaid = false;
    bool in_background = false;
    std::deque<Sample> pad;
    std::deque<Sample> tv;
    Sample tv_state{};
    std::deque<iptv_input_event_t> phone;
    int phone_polls = 0;
    std::vector<std::string> calls;
    std::int32_t opened_user = -1;
};
FakeConsole console;

Sample make_sample(std::uint32_t buttons = 0, unsigned r2 = 0, unsigned x = 128, unsigned y = 128)
{
    Sample sample{};
    std::memcpy(sample.data(), &buttons, sizeof(buttons));
    sample[4] = static_cast<unsigned char>(x);
    sample[5] = static_cast<unsigned char>(y);
    sample[9] = static_cast<unsigned char>(r2);
    sample[76] = 1; // connected
    return sample;
}

Sample tv_key(unsigned char key, std::uint32_t buttons = 0)
{
    Sample sample = make_sample(buttons);
    sample[IPTV_TV_REMOTE_KEY_OFFSET] = key;
    return sample;
}

int read_queue(std::deque<Sample> &from, void *data, std::int32_t capacity)
{
    int count = 0;
    while (count < capacity && !from.empty())
    {
        std::memcpy(static_cast<unsigned char *>(data) +
                        static_cast<std::size_t>(count) * kSampleSize,
                    from.front().data(), kSampleSize);
        from.pop_front();
        ++count;
    }
    return count;
}
} // namespace

extern "C"
{
    int fake_clock_gettime(clockid_t, struct timespec *out)
    {
        out->tv_sec = static_cast<time_t>(console.now_ms / 1000);
        out->tv_nsec = static_cast<long>(console.now_ms % 1000 * 1000000);
        return 0;
    }

    int sceUserServiceInitialize(void *)
    {
        console.calls.emplace_back("user-init");
        return console.user_initialize;
    }
    int sceUserServiceGetInitialUser(std::int32_t *user)
    {
        *user = kUser;
        return console.initial_user;
    }
    int sceUserServiceTerminate(void)
    {
        console.calls.emplace_back("user-terminate");
        return 0;
    }
    int scePadInit(void)
    {
        console.calls.emplace_back("pad-init");
        return console.pad_init;
    }
    int scePadOpen(std::int32_t user, std::int32_t port, std::int32_t, const void *)
    {
        if (port == IPTV_TV_REMOTE_PORT)
        {
            EXPECT_EQ(user, IPTV_TV_REMOTE_USER);
            console.calls.emplace_back("open-tv");
            return console.tv_open;
        }
        EXPECT_EQ(port, 0);
        console.opened_user = user;
        console.calls.emplace_back("open-pad");
        return console.pad_open;
    }
    int scePadClose(std::int32_t handle)
    {
        console.calls.push_back("close-" + std::to_string(handle));
        return 0;
    }
    int scePadRead(std::int32_t handle, void *data, std::int32_t capacity)
    {
        if (handle == kTvHandle)
            return console.tv_read_error != 0 ? console.tv_read_error
                                              : read_queue(console.tv, data, capacity);
        EXPECT_EQ(handle, kPadHandle);
        if (console.pad_read_error != 0)
            return console.pad_read_error;
        const int count = read_queue(console.pad, data, capacity);
        return console.pad_read_count != 0 ? console.pad_read_count : count;
    }
    int scePadReadState(std::int32_t handle, void *data)
    {
        EXPECT_EQ(handle, kTvHandle);
        std::memcpy(data, console.tv_state.data(), kSampleSize);
        return 0;
    }
    int sceSystemServiceGetStatus(void *status)
    {
        auto *bytes = static_cast<unsigned char *>(status);
        bytes[4] = console.overlaid ? 1 : 0;
        bytes[5] = console.in_background ? 1 : 0;
        return console.status_result;
    }

    void iptv_remote_poll(void)
    {
        ++console.phone_polls;
    }
    bool iptv_remote_next(iptv_input_event_t *event)
    {
        if (console.phone.empty())
            return false;
        *event = console.phone.front();
        console.phone.pop_front();
        return true;
    }
}

namespace
{
struct Event
{
    int action;
    bool pressed;
    bool operator==(const Event &) const = default;
};
using Events = std::vector<Event>;

void PrintTo(const Event &event, std::ostream *out)
{
    *out << event.action << (event.pressed ? " down" : " up");
}

Event down(int action)
{
    return {action, true};
}
Event up(int action)
{
    return {action, false};
}

Events drain()
{
    Events events;
    iptv_input_event_t event{};
    while (iptv_input_next(&event))
        events.push_back({event.action, event.pressed});
    return events;
}

class InputTest : public testing::Test
{
  protected:
    void SetUp() override
    {
        console = FakeConsole{};
        ASSERT_TRUE(iptv_input_init());
    }

    void TearDown() override
    {
        // Scheduled actions outlive a shutdown: leave none for the next test.
        iptv_input_schedule_start();
        console.now_ms += 1000000;
        iptv_input_poll();
        iptv_input_shutdown();
    }

    // One poll with these controller samples; returns what it made.
    static Events pad(std::initializer_list<Sample> samples)
    {
        console.pad.insert(console.pad.end(), samples.begin(), samples.end());
        iptv_input_poll();
        return drain();
    }

    static Events tv(std::initializer_list<Sample> samples)
    {
        console.tv.insert(console.tv.end(), samples.begin(), samples.end());
        iptv_input_poll();
        return drain();
    }

    static Events after(std::uint64_t milliseconds)
    {
        console.now_ms += milliseconds;
        iptv_input_poll();
        return drain();
    }
};

struct Mapping
{
    std::uint32_t mask;
    iptv_input_action_t action;
};

TEST_F(InputTest, EveryButtonReportsItsPressAndReleaseOnce)
{
    const Mapping mappings[] = {
        {kCross, IPTV_INPUT_CROSS},
        {kCircle, IPTV_INPUT_CIRCLE},
        {kSquare, IPTV_INPUT_SQUARE},
        {kTriangle, IPTV_INPUT_TRIANGLE},
        {kOptions, IPTV_INPUT_OPTIONS},
        {kL1, IPTV_INPUT_L1},
        {kR1, IPTV_INPUT_R1},
        {kL2, IPTV_INPUT_L2},
        {kTouchpad, IPTV_INPUT_TOUCHPAD},
        {kR2, IPTV_INPUT_PAD_R2},
        {kUp, IPTV_INPUT_UP},
        {kDown, IPTV_INPUT_DOWN},
        {kLeft, IPTV_INPUT_LEFT},
        {kRight, IPTV_INPUT_RIGHT},
    };
    for (const Mapping &mapping : mappings)
    {
        SCOPED_TRACE(mapping.action);
        EXPECT_FALSE(iptv_input_pressed(mapping.action));
        EXPECT_EQ(pad({make_sample(mapping.mask)}), Events{down(mapping.action)});
        EXPECT_TRUE(iptv_input_pressed(mapping.action));
        // Held: no second press, from repeated samples or from an empty read.
        EXPECT_EQ(pad({make_sample(mapping.mask), make_sample(mapping.mask)}), Events{});
        EXPECT_EQ(pad({}), Events{});
        EXPECT_EQ(pad({make_sample()}), Events{up(mapping.action)});
        EXPECT_FALSE(iptv_input_pressed(mapping.action));
    }
}

TEST_F(InputTest, UnknownBitsAndMediaKeysOnTheControllerDoNothing)
{
    const std::uint32_t known = kOptions | kUp | kRight | kDown | kLeft | kL2 | kR2 | kL1 | kR1 |
                                kTriangle | kCircle | kCross | kSquare | kTouchpad | kIntercepted;
    // Includes the bits the TV remote uses for Play, Rewind and Fast forward.
    for (unsigned bit = 0; bit < 32; ++bit)
    {
        const std::uint32_t mask = UINT32_C(1) << bit;
        if ((known & mask) == 0)
            EXPECT_EQ(pad({make_sample(mask), make_sample()}), Events{}) << bit;
    }
    EXPECT_FALSE(iptv_input_pressed(IPTV_INPUT_PLAY_PAUSE));
}

TEST_F(InputTest, ButtonsAreIndependentAndQuickTapsInOneReadAreKept)
{
    EXPECT_EQ(pad({make_sample(kCross), make_sample(kCross | kL1), make_sample(kL1),
                   make_sample(kL1 | kCross), make_sample()}),
              (Events{down(IPTV_INPUT_CROSS), down(IPTV_INPUT_L1), up(IPTV_INPUT_CROSS),
                      down(IPTV_INPUT_CROSS), up(IPTV_INPUT_CROSS), up(IPTV_INPUT_L1)}));
}

TEST_F(InputTest, PressedRejectsActionsOutOfRange)
{
    EXPECT_FALSE(iptv_input_pressed(static_cast<iptv_input_action_t>(-1)));
    EXPECT_FALSE(iptv_input_pressed(IPTV_INPUT_COUNT));
    EXPECT_FALSE(iptv_input_next(nullptr));
}

TEST_F(InputTest, StickMovesOnlyOutsideTheDeadZone)
{
    // 64 either side of the centre: 64 and 192 are still inside.
    const struct
    {
        unsigned x, y;
        int action;
    } cases[] = {
        {128, 128, -1},
        {64, 128, -1},
        {192, 128, -1},
        {128, 64, -1},
        {128, 192, -1},
        {63, 128, IPTV_INPUT_LEFT},
        {193, 128, IPTV_INPUT_RIGHT},
        {128, 63, IPTV_INPUT_UP},
        {128, 193, IPTV_INPUT_DOWN},
        {0, 128, IPTV_INPUT_LEFT},
        {255, 128, IPTV_INPUT_RIGHT},
        {128, 0, IPTV_INPUT_UP},
        {128, 255, IPTV_INPUT_DOWN},
        // The larger movement wins; an exact diagonal counts as vertical.
        {0, 40, IPTV_INPUT_LEFT},
        {40, 0, IPTV_INPUT_UP},
        {0, 0, IPTV_INPUT_UP},
        {28, 228, IPTV_INPUT_DOWN},
    };
    for (const auto &test : cases)
    {
        const Events events = pad({make_sample(0, 0, test.x, test.y), make_sample()});
        const Events expected =
            test.action < 0 ? Events{} : Events{down(test.action), up(test.action)};
        EXPECT_EQ(events, expected) << test.x << "," << test.y;
    }
}

TEST_F(InputTest, DpadWinsOverTheStickAndUpOverOtherArrows)
{
    EXPECT_EQ(pad({make_sample(0, 0, 0, 128)}), Events{down(IPTV_INPUT_LEFT)});
    EXPECT_EQ(pad({make_sample(kRight, 0, 0, 128)}),
              (Events{up(IPTV_INPUT_LEFT), down(IPTV_INPUT_RIGHT)}));
    EXPECT_TRUE(iptv_input_pressed(IPTV_INPUT_RIGHT));
    EXPECT_FALSE(iptv_input_pressed(IPTV_INPUT_LEFT));
    // Letting go of the arrow falls back to the stick, which is still held.
    EXPECT_EQ(pad({make_sample(0, 0, 0, 128)}),
              (Events{up(IPTV_INPUT_RIGHT), down(IPTV_INPUT_LEFT)}));
    EXPECT_EQ(pad({make_sample()}), Events{up(IPTV_INPUT_LEFT)});
    EXPECT_EQ(pad({make_sample(kUp | kRight), make_sample()}),
              (Events{down(IPTV_INPUT_UP), up(IPTV_INPUT_UP)}));
}

TEST_F(InputTest, HeldDirectionRepeatsAfterTheDelayAndThenSteadily)
{
    for (const Sample &held : {make_sample(kDown), make_sample(0, 0, 128, 255)})
    {
        ASSERT_EQ(pad({held}), Events{down(IPTV_INPUT_DOWN)});
        EXPECT_EQ(after(IPTV_INPUT_REPEAT_DELAY_MS - 1), Events{});
        EXPECT_EQ(after(1), Events{down(IPTV_INPUT_DOWN)});
        for (int i = 0; i < 3; ++i)
        {
            EXPECT_EQ(after(IPTV_INPUT_REPEAT_MS - 1), Events{});
            EXPECT_EQ(after(1), Events{down(IPTV_INPUT_DOWN)});
        }
        // Still one release, and nothing after it.
        EXPECT_EQ(pad({make_sample()}), Events{up(IPTV_INPUT_DOWN)});
        EXPECT_EQ(after(10000), Events{});
    }
}

TEST_F(InputTest, LatePollGivesOneRepeatNotABurst)
{
    ASSERT_EQ(pad({make_sample(kRight)}), Events{down(IPTV_INPUT_RIGHT)});
    EXPECT_EQ(after(5000), Events{down(IPTV_INPUT_RIGHT)});
    EXPECT_EQ(after(0), Events{});
    EXPECT_EQ(after(IPTV_INPUT_REPEAT_MS), Events{down(IPTV_INPUT_RIGHT)});
}

TEST_F(InputTest, ChangingDirectionStartsTheDelayAgain)
{
    ASSERT_EQ(pad({make_sample(kRight)}), Events{down(IPTV_INPUT_RIGHT)});
    ASSERT_EQ(after(IPTV_INPUT_REPEAT_DELAY_MS), Events{down(IPTV_INPUT_RIGHT)});
    ASSERT_EQ(pad({make_sample(kLeft)}), (Events{up(IPTV_INPUT_RIGHT), down(IPTV_INPUT_LEFT)}));
    EXPECT_EQ(after(IPTV_INPUT_REPEAT_DELAY_MS - 1), Events{});
    EXPECT_EQ(after(1), Events{down(IPTV_INPUT_LEFT)});
}

TEST_F(InputTest, ButtonsDoNotRepeat)
{
    ASSERT_EQ(pad({make_sample(kCross)}), Events{down(IPTV_INPUT_CROSS)});
    EXPECT_EQ(after(10000), Events{});
}

// vod_test.cpp covers the rule in the header by itself; these read it out of the pad's samples.
TEST_F(InputTest, R2ReportsTheNormalPressAndTheDeepOneSeparately)
{
    ASSERT_EQ(pad({make_sample()}), Events{});
    EXPECT_EQ(pad({make_sample(kR2, 30)}), Events{down(IPTV_INPUT_PAD_R2)});
    EXPECT_EQ(pad({make_sample(kR2, 229)}), Events{});
    // The digital bit has not changed: only the travel fires this.
    EXPECT_EQ(pad({make_sample(kR2, 230)}), Events{down(IPTV_INPUT_PAD_R2_DEEP)});
    EXPECT_EQ(pad({make_sample(kR2, 255), make_sample(kR2, 200), make_sample(kR2, 255)}), Events{});
    EXPECT_EQ(after(10000), Events{});
    // Not far enough up to count as let go.
    EXPECT_EQ(pad({make_sample(kR2, 65), make_sample(kR2, 255)}), Events{});
    EXPECT_EQ(pad({make_sample(kR2, 64), make_sample(kR2, 255)}),
              Events{down(IPTV_INPUT_PAD_R2_DEEP)});
    EXPECT_EQ(pad({make_sample()}), Events{up(IPTV_INPUT_PAD_R2)});
}

TEST_F(InputTest, R2FastDeepPressesWithinOneReadAllCount)
{
    EXPECT_EQ(pad({make_sample(), make_sample(kR2, 255), make_sample(), make_sample(kR2, 255)}),
              (Events{down(IPTV_INPUT_PAD_R2), down(IPTV_INPUT_PAD_R2_DEEP), up(IPTV_INPUT_PAD_R2),
                      down(IPTV_INPUT_PAD_R2), down(IPTV_INPUT_PAD_R2_DEEP)}));
}

TEST_F(InputTest, R2HeldAcrossAReopenIsNotASecondDeepPress)
{
    ASSERT_EQ(pad({make_sample(), make_sample(kR2, 255)}).size(), 2U);
    iptv_input_shutdown();
    ASSERT_TRUE(iptv_input_init());
    EXPECT_EQ(pad({make_sample(kR2, 255)}), Events{down(IPTV_INPUT_PAD_R2)});
    EXPECT_EQ(
        pad({make_sample(), make_sample(kR2, 255)}),
        (Events{up(IPTV_INPUT_PAD_R2), down(IPTV_INPUT_PAD_R2), down(IPTV_INPUT_PAD_R2_DEEP)}));
}

TEST_F(InputTest, R2HeldThroughADisconnectOrTheSystemMenuIsNotADeepPress)
{
    Sample gone = make_sample(kR2, 0);
    gone[76] = 0;
    for (const Sample &neutral : {gone, make_sample(kR2 | kIntercepted, 0)})
    {
        ASSERT_EQ(pad({make_sample()}), Events{});
        ASSERT_EQ(pad({make_sample(kR2, 100)}), Events{down(IPTV_INPUT_PAD_R2)});
        // Its zero travel must not arm the trigger either.
        EXPECT_EQ(pad({neutral}), Events{up(IPTV_INPUT_PAD_R2)});
        EXPECT_EQ(pad({make_sample(kR2, 255)}), Events{down(IPTV_INPUT_PAD_R2)});
        EXPECT_EQ(pad({make_sample()}), Events{up(IPTV_INPUT_PAD_R2)});
    }
}

TEST_F(InputTest, DisconnectReleasesEverythingAndReconnectWorks)
{
    ASSERT_EQ(pad({make_sample(kCross | kLeft)}),
              (Events{down(IPTV_INPUT_CROSS), down(IPTV_INPUT_LEFT)}));
    // A disconnected sample can still carry old buttons and a stick at 0,0.
    Sample gone = make_sample(kCross | kLeft, 0, 0, 0);
    gone[76] = 0;
    EXPECT_EQ(pad({gone}), (Events{up(IPTV_INPUT_CROSS), up(IPTV_INPUT_LEFT)}));
    EXPECT_FALSE(iptv_input_pressed(IPTV_INPUT_CROSS));
    EXPECT_FALSE(iptv_input_pressed(IPTV_INPUT_LEFT));
    console.pad.push_back(gone);
    EXPECT_EQ(after(10000), Events{});
    EXPECT_EQ(pad({make_sample(kCircle), make_sample()}),
              (Events{down(IPTV_INPUT_CIRCLE), up(IPTV_INPUT_CIRCLE)}));
}

TEST_F(InputTest, SystemMenuTakingTheControllerReleasesEverything)
{
    ASSERT_EQ(pad({make_sample(kCross, 0, 255, 128)}),
              (Events{down(IPTV_INPUT_CROSS), down(IPTV_INPUT_RIGHT)}));
    EXPECT_EQ(pad({make_sample(kCross | kIntercepted, 0, 255, 128)}),
              (Events{up(IPTV_INPUT_CROSS), up(IPTV_INPUT_RIGHT)}));
    EXPECT_EQ(after(10000), Events{});
}

TEST_F(InputTest, ReadErrorInventsNothingAndLaterReadsStillWork)
{
    ASSERT_EQ(pad({make_sample(kCross)}), Events{down(IPTV_INPUT_CROSS)});
    console.pad_read_error = kPadError;
    EXPECT_EQ(pad({}), Events{});
    EXPECT_TRUE(iptv_input_pressed(IPTV_INPUT_CROSS)); // Last known, not released.
    // The TV remote is a handle of its own.
    EXPECT_EQ(tv({tv_key(15), tv_key(0)}),
              (Events{down(IPTV_INPUT_CIRCLE), up(IPTV_INPUT_CIRCLE)}));
    console.pad_read_error = 0;
    EXPECT_EQ(pad({make_sample()}), Events{up(IPTV_INPUT_CROSS)});
}

// Suspected bug: when every read fails (instead of a sample that says disconnected), the
// last direction stays held and repeats until a read works again. Unproven on a console:
// it depends on whether scePadRead ever keeps failing for a controller that was there.
TEST_F(InputTest, DISABLED_DirectionStopsRepeatingWhileEveryReadFails)
{
    ASSERT_EQ(pad({make_sample(kDown)}), Events{down(IPTV_INPUT_DOWN)});
    console.pad_read_error = kPadError;
    after(1000);
    EXPECT_EQ(after(10000), Events{});
    EXPECT_FALSE(iptv_input_pressed(IPTV_INPUT_DOWN));
}

TEST_F(InputTest, ReadCountAboveTheBufferIsClamped)
{
    for (std::size_t i = 0; i < kBatch; ++i)
        console.pad.push_back(make_sample());
    console.pad.back() = make_sample(kCross);
    console.pad_read_count = 1000; // Reading past 64 samples is for the sanitizer to find.
    EXPECT_EQ(pad({}), Events{down(IPTV_INPUT_CROSS)});
}

TEST_F(InputTest, FullQueueDropsTheOldestEvents)
{
    // 64 slots hold 63 events: the first two of these 65 go.
    for (int i = 0; i < 32; ++i)
    {
        console.pad.push_back(make_sample(i == 0 ? kTriangle : kCross));
        console.pad.push_back(make_sample());
    }
    iptv_input_poll();
    console.pad.push_back(make_sample(kSquare));
    iptv_input_poll();
    Events expected;
    for (int i = 0; i < 31; ++i)
    {
        expected.push_back(down(IPTV_INPUT_CROSS));
        expected.push_back(up(IPTV_INPUT_CROSS));
    }
    expected.push_back(down(IPTV_INPUT_SQUARE));
    EXPECT_EQ(drain(), expected);
    // It is a ring: it goes on working after the wrap.
    EXPECT_EQ(pad({make_sample()}), Events{up(IPTV_INPUT_SQUARE)});
}

TEST_F(InputTest, TvRemoteKeysBecomeActions)
{
    const struct
    {
        unsigned char key;
        int action;
    } keys[] = {
        {13, IPTV_INPUT_CROSS},      {15, IPTV_INPUT_CIRCLE},     {18, IPTV_INPUT_OPTIONS},
        {27, IPTV_INPUT_OPTIONS},    {22, IPTV_INPUT_PLAY_PAUSE}, {26, IPTV_INPUT_PLAY_PAUSE},
        {45, IPTV_INPUT_PLAY_PAUSE}, {23, IPTV_INPUT_LEFT},       {24, IPTV_INPUT_RIGHT},
        {41, IPTV_INPUT_R1},         {42, IPTV_INPUT_L1},
    };
    for (const auto &test : keys)
    {
        SCOPED_TRACE(static_cast<int>(test.key));
        EXPECT_EQ(tv({tv_key(test.key)}), Events{down(test.action)});
        EXPECT_TRUE(iptv_input_pressed(static_cast<iptv_input_action_t>(test.action)));
        EXPECT_EQ(tv({tv_key(0)}), Events{up(test.action)});
    }
    EXPECT_EQ(tv({tv_key(99), tv_key(0)}), Events{});
    // R2 from a remote is Back to live, not the controller's trigger, and has no travel.
    Sample r2 = make_sample(kR2, 255);
    EXPECT_EQ(tv({make_sample(), r2, make_sample()}),
              (Events{down(IPTV_INPUT_GO_LIVE), up(IPTV_INPUT_GO_LIVE)}));
}

TEST_F(InputTest, TvRemoteArrowsRepeatAndItsStickBytesAreIgnored)
{
    EXPECT_EQ(tv({make_sample(0, 0, 0, 0)}), Events{});
    ASSERT_EQ(tv({make_sample(kUp)}), Events{down(IPTV_INPUT_UP)});
    EXPECT_EQ(after(IPTV_INPUT_REPEAT_DELAY_MS), Events{down(IPTV_INPUT_UP)});
    EXPECT_EQ(tv({make_sample()}), Events{up(IPTV_INPUT_UP)});
    EXPECT_EQ(after(10000), Events{});
}

TEST_F(InputTest, TvRemoteInterceptedKeysCountOnlyWhileTheAppHasTheScreen)
{
    const Sample ok = tv_key(13, kIntercepted);
    EXPECT_EQ(tv({ok, tv_key(0)}), (Events{down(IPTV_INPUT_CROSS), up(IPTV_INPUT_CROSS)}));
    console.overlaid = true;
    EXPECT_EQ(tv({ok, tv_key(0)}), Events{});
    console.overlaid = false;
    console.in_background = true;
    EXPECT_EQ(tv({ok, tv_key(0)}), Events{});
    console.in_background = false;
    console.status_result = -1; // Unknown: leave the key to the system.
    EXPECT_EQ(tv({ok, tv_key(0)}), Events{});
}

TEST_F(InputTest, TvRemoteKeyHeldSinceBeforeOpeningCountsOnlyOnceLetGo)
{
    iptv_input_shutdown();
    console.tv_state = tv_key(13);
    ASSERT_TRUE(iptv_input_init());
    EXPECT_EQ(tv({tv_key(13), tv_key(13)}), Events{});
    EXPECT_EQ(tv({tv_key(0), tv_key(13)}), Events{down(IPTV_INPUT_CROSS)});
}

TEST_F(InputTest, ControllerAndTvRemoteHoldTheirOwnButtons)
{
    ASSERT_EQ(pad({make_sample(kCross | kLeft)}).size(), 2U);
    ASSERT_EQ(tv({tv_key(13, kLeft)}).size(), 2U);
    pad({make_sample()});
    EXPECT_TRUE(iptv_input_pressed(IPTV_INPUT_CROSS));
    EXPECT_TRUE(iptv_input_pressed(IPTV_INPUT_LEFT));
    tv({tv_key(0)});
    EXPECT_FALSE(iptv_input_pressed(IPTV_INPUT_CROSS));
    EXPECT_FALSE(iptv_input_pressed(IPTV_INPUT_LEFT));
}

TEST_F(InputTest, TvRemoteReadErrorLeavesTheControllerWorking)
{
    console.tv_read_error = kPadError;
    EXPECT_EQ(pad({make_sample(kCross)}), Events{down(IPTV_INPUT_CROSS)});
}

TEST_F(InputTest, PhoneEventsComeAfterTheControllersOwn)
{
    console.phone.push_back({IPTV_INPUT_GO_LIVE, true});
    const int polls = console.phone_polls;
    EXPECT_EQ(pad({make_sample(kCross)}),
              (Events{down(IPTV_INPUT_CROSS), down(IPTV_INPUT_GO_LIVE)}));
    EXPECT_EQ(console.phone_polls, polls + 1);
}

TEST_F(InputTest, ScheduledActionsFireInTimeOnceStarted)
{
    ASSERT_TRUE(iptv_input_schedule(500, IPTV_INPUT_CROSS));
    ASSERT_TRUE(iptv_input_schedule(100, IPTV_INPUT_DOWN));
    EXPECT_EQ(after(10000), Events{}); // Not started.
    iptv_input_schedule_start();
    EXPECT_EQ(after(99), Events{});
    EXPECT_EQ(after(1), (Events{down(IPTV_INPUT_DOWN), up(IPTV_INPUT_DOWN)}));
    iptv_input_schedule_start(); // Already running: the clock is not started again.
    EXPECT_EQ(after(399), Events{});
    EXPECT_EQ(after(1), (Events{down(IPTV_INPUT_CROSS), up(IPTV_INPUT_CROSS)}));
    EXPECT_EQ(after(10000), Events{});
    // All fired: a new schedule gets a clock of its own.
    ASSERT_TRUE(iptv_input_schedule(50, IPTV_INPUT_L1));
    EXPECT_EQ(after(10000), Events{});
    iptv_input_schedule_start();
    EXPECT_EQ(after(49), Events{});
    EXPECT_EQ(after(1), (Events{down(IPTV_INPUT_L1), up(IPTV_INPUT_L1)}));
}

TEST_F(InputTest, ScheduleRefusesBadActionsAndMoreThanItHolds)
{
    EXPECT_FALSE(iptv_input_schedule(0, IPTV_INPUT_COUNT));
    EXPECT_FALSE(iptv_input_schedule(0, static_cast<iptv_input_action_t>(-1)));
    for (unsigned i = 0; i < 64; ++i)
        ASSERT_TRUE(iptv_input_schedule(i, IPTV_INPUT_CROSS)) << i;
    EXPECT_FALSE(iptv_input_schedule(0, IPTV_INPUT_CROSS));
    iptv_input_schedule_start();
    after(0);
    EXPECT_TRUE(iptv_input_schedule(1000, IPTV_INPUT_CROSS)); // One fired and left room.
}

TEST_F(InputTest, ShutdownClosesBothHandlesForgetsInputAndIsRepeatable)
{
    EXPECT_EQ(console.opened_user, kUser);
    console.pad.push_back(make_sample(kCross | kLeft));
    iptv_input_poll();
    console.calls.clear();
    iptv_input_shutdown();
    EXPECT_EQ(console.calls, (std::vector<std::string>{"close-9", "close-7", "user-terminate"}));
    EXPECT_EQ(drain(), Events{});
    EXPECT_FALSE(iptv_input_pressed(IPTV_INPUT_CROSS));
    EXPECT_FALSE(iptv_input_pressed(IPTV_INPUT_LEFT));

    console.calls.clear();
    iptv_input_shutdown();
    EXPECT_EQ(console.calls, std::vector<std::string>{});
    // Without a controller a poll still serves the phone, and reads no pad.
    console.pad.push_back(make_sample(kCross));
    const int polls = console.phone_polls;
    iptv_input_poll();
    EXPECT_EQ(console.phone_polls, polls + 1);
    EXPECT_EQ(console.pad.size(), 1U);
}

class InputInitTest : public testing::Test
{
  protected:
    void SetUp() override
    {
        console = FakeConsole{};
    }
    void TearDown() override
    {
        iptv_input_shutdown();
    }
    static bool called(const char *name)
    {
        return std::find(console.calls.begin(), console.calls.end(), name) != console.calls.end();
    }
};

TEST_F(InputInitTest, FailureReleasesOnlyWhatWasTaken)
{
    const struct
    {
        const char *name;
        int initial_user, pad_init, pad_open;
    } failures[] = {
        {"no user", -1, 0, kPadHandle},
        {"pad library", 0, -1, kPadHandle},
        {"pad port", 0, 0, -1},
    };
    for (const auto &failure : failures)
    {
        SCOPED_TRACE(failure.name);
        console = FakeConsole{};
        console.initial_user = failure.initial_user;
        console.pad_init = failure.pad_init;
        console.pad_open = failure.pad_open;
        EXPECT_FALSE(iptv_input_init());
        EXPECT_TRUE(called("user-terminate"));
        EXPECT_FALSE(called("close-7"));
        EXPECT_FALSE(called("open-tv"));
        // And it can be tried again.
        console = FakeConsole{};
        EXPECT_TRUE(iptv_input_init());
        iptv_input_shutdown();
    }
}

TEST_F(InputInitTest, UserServiceStartedBySomeoneElseIsNotTerminated)
{
    console.user_initialize = static_cast<int>(0x80960003U);
    ASSERT_TRUE(iptv_input_init());
    iptv_input_shutdown();
    EXPECT_TRUE(called("close-7"));
    EXPECT_FALSE(called("user-terminate"));

    console.pad_open = -1;
    EXPECT_FALSE(iptv_input_init());
    EXPECT_FALSE(called("user-terminate"));
}

TEST_F(InputInitTest, ControllerWorksWithoutATvRemotePort)
{
    console.tv_open = kPadError;
    ASSERT_TRUE(iptv_input_init());
    console.pad.push_back(make_sample(kCross));
    console.tv.push_back(tv_key(15));
    iptv_input_poll();
    EXPECT_EQ(drain(), Events{down(IPTV_INPUT_CROSS)});
    iptv_input_shutdown();
    EXPECT_FALSE(called("close-9"));
}
} // namespace
