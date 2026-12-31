// ProsperoTV - Tests of the messaging system: the corner, toasts, routing, fields and dialogs.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later

#include "core/save_file.hpp"
#include "tv/i18n.hpp"
#include "tv/form_flow.hpp"
#include "tv/messages.hpp"
#include "tv/model.hpp"
#include "tv/notice_routes.hpp"
#include "tv/status_text.hpp"
#include "tv/ui_session.hpp"
#include "tv/widgets/corner.hpp"
#include "tv/widgets/dialog_view.hpp"
#include "tv/widgets/field_message.hpp"
#include "tv/widgets/tokens.hpp"

#include <gtest/gtest.h>

#include <cstdlib>
#include <set>
#include <string>

namespace
{
using ptv::Corner;
using ptv::Messages;
using ptv::MessageState;
using ptv::NoticeCode;
using ptv::Pattern;
using ptv::SourcesHealthView;
using ptv::ToastCode;

struct Fonts
{
    hui::gfx::Font regular, semibold;
    hui::ui::Fonts fonts;
    Fonts()
    {
        const char *dir = std::getenv("KIT_FONTS");
        load(dir, "inter-regular.huifont", &regular, &fonts.regular);
        load(dir, "inter-semibold.huifont", &semibold, &fonts.semibold);
    }
    static void load(const char *dir, const char *name, hui::gfx::Font *font,
                     hui::ui::FontRef *ref)
    {
        std::string data;
        const std::string path = std::string(dir != nullptr ? dir : ".") + "/" + name;
        ASSERT_TRUE(hui::save::read_file(path, &data, 64u << 20) && font->load(data)) << path;
        ref->font = font;
        ref->texture = 1;
    }
};
const Fonts &fonts()
{
    static const Fonts set;
    return set;
}

// Each language in turn, English after.
template <class Visit> void each_language(const Visit &visit)
{
    for (unsigned language = 1; language <= 9; ++language)
    {
        ptv::set_interface_language(language);
        visit(language);
    }
    ptv::set_interface_language(1);
}

ptv::Notice notice(NoticeCode code, bool own = false)
{
    ptv::Notice n;
    n.code = code;
    n.own = own;
    const auto text = ptv::notice_text(n);
    n.title = text.title;
    n.body = text.body;
    return n;
}

// `failures` refreshes failed, then `successes` worked: the last outcome is a success if any.
SourcesHealthView health(bool refreshing = false, unsigned failures = 0, bool offline = false,
                         unsigned successes = 0)
{
    SourcesHealthView view;
    view.refreshing = refreshing;
    view.finished = failures + successes;
    view.failed = failures > 0 && successes == 0;
    view.offline = offline;
    return view;
}

bool equal(const ptv::Color &a, const ptv::Color &b)
{
    return a.r == b.r && a.g == b.g && a.b == b.b && a.a == b.a;
}

bool same(const float (&rgba)[4], const ptv::Color &color)
{
    return rgba[0] == color.r && rgba[1] == color.g && rgba[2] == color.b && rgba[3] == color.a;
}

TEST(Corner, NothingUnderOneSecond)
{
    MessageState state;
    Messages messages(state);
    messages.update(health(true, 0, false), 10'000);
    messages.update(health(true, 0, false), 10'900);
    EXPECT_EQ(messages.corner(), Corner::none);
    messages.update(health(false, 0, false), 10'950); // done in under a second: never shown
    messages.update(health(false, 0, false), 12'000);
    EXPECT_EQ(messages.corner(), Corner::none);
    messages.update(health(true, 0, false), 13'000);
    messages.update(health(true, 0, false), 14'000);
    EXPECT_EQ(messages.corner(), Corner::refreshing);
}

TEST(Corner, StaysAtLeastOneSecond)
{
    MessageState state;
    Messages messages(state);
    messages.update(health(true, 0, false), 0);
    messages.update(health(true, 0, false), 1'000);
    ASSERT_EQ(messages.corner(), Corner::refreshing);
    messages.update(health(false, 0, false), 1'100);
    EXPECT_EQ(messages.corner(), Corner::refreshing);
    messages.update(health(false, 0, false), 1'999);
    EXPECT_EQ(messages.corner(), Corner::refreshing);
    messages.update(health(false, 0, false), 2'000);
    EXPECT_EQ(messages.corner(), Corner::none);
}

TEST(Corner, OfflineBeatsFailedBeatsRefreshing)
{
    MessageState state;
    Messages messages(state);
    messages.update(health(true, 0, false), 0);
    messages.update(health(true, 0, false), 1'000);
    ASSERT_EQ(messages.corner(), Corner::refreshing);
    messages.update(health(true, 1, false), 2'000); // one failed, another still runs
    EXPECT_EQ(messages.corner(), Corner::refresh_failed);
    messages.update(health(true, 2, true), 3'000);
    EXPECT_EQ(messages.corner(), Corner::offline);
}

TEST(Corner, NeverNamesASource)
{
    std::set<std::string> words;
    each_language(
        [&](unsigned)
        {
            for (Corner corner : {Corner::refreshing, Corner::refresh_failed, Corner::offline})
                words.insert(ptv::tr(Messages::corner_key(corner)));
        });
    MessageState state;
    Messages messages(state);
    for (std::uint64_t now = 0; now <= 3'000; now += 500)
        messages.update(health(true, now >= 2'000 ? 1u : 0u, false), now);
    const auto view = messages.corner_view();
    ASSERT_TRUE(view);
    // Its words are its three keys' and nothing else: no name can reach it.
    EXPECT_TRUE(words.contains(view->text)) << view->text;
    EXPECT_TRUE(view->problem);
}

TEST(Corner, ClearsWhenSourcesIsOpenedAndReturnsOnTheNextFailure)
{
    MessageState state;
    Messages messages(state);
    messages.update(health(false, 1, false), 0);
    messages.update(health(false, 1, false), 1'000);
    ASSERT_EQ(messages.corner(), Corner::refresh_failed);
    messages.sources_opened();
    messages.update(health(false, 1, false), 2'000);
    EXPECT_EQ(messages.corner(), Corner::none);
    messages.update(health(false, 1, false), 9'000);
    EXPECT_EQ(messages.corner(), Corner::none);
    messages.update(health(false, 2, false), 10'000);
    messages.update(health(false, 2, false), 11'000);
    EXPECT_EQ(messages.corner(), Corner::refresh_failed);
}

TEST(Corner, FitsGermanAndArabicIn360)
{
    const auto &set = fonts().fonts;
    each_language(
        [&](unsigned language)
        {
            for (Corner corner : {Corner::refreshing, Corner::refresh_failed, Corner::offline})
            {
                const std::string words = ptv::tr(Messages::corner_key(corner));
                EXPECT_LE(set.semibold.font->measure(words, ptv::widgets::kCornerText),
                          ptv::widgets::corner_text_room())
                    << language << ": " << words;
                const auto r = ptv::widgets::corner_rect(set, {words, true}, 1824.0f, 136.0f);
                EXPECT_LE(r.w, ptv::widgets::kCornerMaxWidth) << words;
                EXPECT_EQ(r.h, ptv::widgets::kCornerHeight);
            }
        });
}

TEST(Messages, AcknowledgedSurvivesPlayback)
{
    ptv::UiSession session;
    {
        Messages messages(session.messages); // the first App's
        messages.update(health(false, 1, false), 0);
        messages.update(health(false, 1, false), 1'000);
        ASSERT_EQ(messages.corner(), Corner::refresh_failed);
        messages.sources_opened();
        messages.update(health(false, 1, false), 2'000);
    }
    // Playback: the App went, the session and the Model's count stayed.
    Messages again(session.messages);
    again.update(health(false, 1, false), 60'000);
    again.update(health(false, 1, false), 61'000);
    EXPECT_EQ(again.corner(), Corner::none);
    // A restore makes a new Model: its count starts again.
    session.reset();
    again.update(health(false, 0, false), 62'000);
    again.update(health(false, 1, false), 63'000);
    again.update(health(false, 1, false), 64'000);
    EXPECT_EQ(again.corner(), Corner::refresh_failed);
}

TEST(Toast, ANewOneReplacesTheOld)
{
    MessageState state;
    Messages messages(state);
    messages.update(health(), 1'000);
    messages.confirm(ToastCode::added_favorite, "Channel 01");
    messages.update(health(), 2'000);
    messages.confirm(ToastCode::removed_favorite, "Channel 02");
    messages.update(health(), 2'000); // stamped by the frame that follows
    const auto toast = messages.toast();
    ASSERT_TRUE(toast);
    EXPECT_EQ(toast->text, "Removed from Favorites");
    EXPECT_EQ(toast->object, "Channel 02");
    EXPECT_EQ(messages.toast_serial(), 2u);
    messages.update(health(), 2'000 + Messages::kToastMs - 1);
    EXPECT_TRUE(messages.toast());
    messages.update(health(), 2'000 + Messages::kToastMs);
    EXPECT_FALSE(messages.toast());
}

TEST(Toast, NoFullStopInAnyLanguage)
{
    each_language(
        [&](unsigned language)
        {
            for (unsigned i = 0; i < static_cast<unsigned>(ToastCode::count); ++i)
                if (const char *english = Messages::toast_key(static_cast<ToastCode>(i)))
                {
                    const std::string text = ptv::tr(english);
                    ASSERT_FALSE(text.empty());
                    EXPECT_NE(text.back(), '.') << language << ": " << text;
                    EXPECT_EQ(text.find("\xe2\x80\xa6"), std::string::npos) << text;
                }
        });
}

// Every notice a toast says, with the viewer's action it confirms.
TEST(Toast, OnlyOwnActions)
{
    const std::set<NoticeCode> own = {
        NoticeCode::recording_scheduled, // Record, on a program
        NoticeCode::reminder_set,        // Remind me
        NoticeCode::recording_stopping,  // Stop recording
        NoticeCode::programme_job_removed, // Remove, on a scheduled program
        NoticeCode::now_using,           // Use this source
        NoticeCode::list_updated,        // Refresh (only when pressed)
        NoticeCode::sleep_finished,      // the sleep timer the viewer set
        NoticeCode::parental_locked,     // Lock
        NoticeCode::pin_unlocked,        // the PIN, typed
        NoticeCode::pin_saved,           // the new PIN, typed twice
    };
    for (const auto &route : ptv::notice_routes())
        EXPECT_EQ(route.pattern == Pattern::toast, own.contains(route.code))
            << static_cast<int>(route.code) << " " << ptv::pattern_name(route.pattern);
}

TEST(NoticeRoutes, EveryCodeHasAPattern)
{
    const auto routes = ptv::notice_routes();
    ASSERT_EQ(routes.size(), static_cast<std::size_t>(NoticeCode::count));
    for (std::size_t i = 0; i < routes.size(); ++i)
    {
        EXPECT_EQ(static_cast<std::size_t>(routes[i].code), i);
        EXPECT_EQ(&ptv::notice_route(static_cast<NoticeCode>(i)), &routes[i]);
        if (routes[i].pattern == Pattern::toast)
            EXPECT_NE(routes[i].toast, ToastCode::count) << i;
        if (routes[i].pattern == Pattern::field)
            EXPECT_NE(routes[i].field, ptv::FieldId::none) << i;
    }
}

TEST(NoticeRoutes, FieldErrorsStayOnTheField)
{
    MessageState state;
    Messages messages(state);
    for (NoticeCode code : {NoticeCode::address_listed, NoticeCode::addresses_full,
                            NoticeCode::keep_one_address})
    {
        EXPECT_EQ(messages.route(notice(code)), Pattern::field);
        EXPECT_FALSE(messages.toast());
        EXPECT_FALSE(messages.blocking());
        const auto field = messages.field(ptv::FieldId::source_host);
        ASSERT_TRUE(field);
        EXPECT_EQ(field->text, notice(code).title);
        EXPECT_FALSE(messages.field(ptv::FieldId::form_step));
    }
    messages.set_field(ptv::FieldId::source_host, std::nullopt); // the field changed
    EXPECT_FALSE(messages.field(ptv::FieldId::source_host));
}

// A form's own refusals are its step's field.
TEST(NoticeRoutes, AFormsRefusalsAreItsStepsField)
{
    for (auto code = static_cast<int>(NoticeCode::field_needs_scheme);
         code <= static_cast<int>(NoticeCode::field_full); ++code)
    {
        const auto &route = ptv::notice_route(static_cast<NoticeCode>(code));
        EXPECT_EQ(route.pattern, Pattern::field) << code;
        EXPECT_EQ(route.field, ptv::FieldId::form_step) << code;
    }
}

TEST(NoticeRoutes, ARefreshTheViewerDidNotAskForIsSilent)
{
    MessageState state;
    Messages messages(state);
    EXPECT_EQ(messages.route(notice(NoticeCode::list_updated)), Pattern::log_only);
    EXPECT_FALSE(messages.toast());
    EXPECT_EQ(messages.route(notice(NoticeCode::list_updated, true)), Pattern::toast);
    ASSERT_TRUE(messages.toast());
    EXPECT_EQ(messages.toast()->text, "Lists refreshed"); // no count
    // A failure is never a toast: the corner and the source's row say it.
    MessageState other;
    Messages quiet(other);
    quiet.route(notice(NoticeCode::list_not_updated));
    EXPECT_FALSE(quiet.toast());
    EXPECT_FALSE(quiet.blocking());
    EXPECT_TRUE(quiet.sources_notes().empty());
}

TEST(NoticeRoutes, NotesStayOnSourcesOncePerCode)
{
    MessageState state;
    Messages messages(state);
    messages.route(notice(NoticeCode::import_failed));
    messages.route(notice(NoticeCode::import_failed));
    auto many = notice(NoticeCode::too_many_channels);
    many.source = 1;
    messages.route(many);
    EXPECT_EQ(messages.sources_notes().size(), 1u); // the app's own, beside the title
    EXPECT_EQ(messages.sources_notes(1).size(), 1u);
    auto updated = notice(NoticeCode::list_updated);
    updated.source = 1;
    messages.route(updated);
    EXPECT_EQ(messages.sources_notes().size(), 1u);
    EXPECT_TRUE(messages.sources_notes(1).empty());
}

TEST(NoticeRoutes, AReminderOffersWatchOnlyWithItsChannel)
{
    MessageState state;
    Messages messages(state);
    auto starting = notice(NoticeCode::programme_starting);
    messages.route(starting);
    ASSERT_TRUE(messages.blocking());
    EXPECT_EQ(messages.blocking()->verbs.size(), 1u);
    messages.answered();
    starting.channel = "c01.xx";
    messages.route(starting);
    ASSERT_EQ(messages.blocking()->verbs.size(), 2u);
    EXPECT_EQ(messages.blocking()->verbs[0].verb, ptv::widgets::Verb::watch);
    EXPECT_EQ(messages.blocking()->channel, "c01.xx");
}

TEST(StorageOutcome, IsACodeAcrossTheMenuRestart)
{
    // The menu that says it may be in another language (a restore brought it).
    ptv::set_interface_language(4); // German
    MessageState state;
    Messages messages(state);
    messages.storage_done({ptv::StorageResult::backed_up, {}});
    ASSERT_TRUE(messages.toast());
    EXPECT_EQ(messages.toast()->text, ptv::tr("Backup saved to USB"));
    EXPECT_NE(messages.toast()->text, "Backup saved to USB");
    messages.storage_done(
        {ptv::StorageResult::failed, "The backup could not be written. Check the USB drive and "
                                     "free space."});
    ASSERT_TRUE(messages.blocking());
    EXPECT_EQ(messages.blocking()->body,
              ptv::tr("The backup could not be written. Check the USB drive and free space."));
    ptv::set_interface_language(1);
}

TEST(Dialog, AtMostThreeVerbs)
{
    using ptv::widgets::Verb;
    auto view = ptv::widgets::problem("Title", "Body.");
    view.focus = 4;
    for (int i = 0; i < 5; ++i)
        view.verbs.push_back({"Verb " + std::to_string(i), Verb::back});
    const auto content = ptv::widgets::dialog_content(view);
    EXPECT_EQ(content.buttons.size(), 3u);
    EXPECT_EQ(content.default_button, 2);
    view.focus = 1;
    EXPECT_EQ(ptv::widgets::dialog_content(view).default_button, 1);
    // A blocked message always has a way out.
    MessageState state;
    Messages messages(state);
    messages.block(ptv::widgets::problem("Title", {}));
    ASSERT_TRUE(messages.blocking());
    EXPECT_EQ(messages.blocking()->verbs.size(), 1u);
}

TEST(Problem, TextSitsOnS1OrS2)
{
    const auto &set = fonts().fonts;
    for (auto surface : {ptv::widgets::ProblemSurface::s1, ptv::widgets::ProblemSurface::s2})
    {
        const auto color = ptv::widgets::problem_surface(surface);
        EXPECT_TRUE(equal(color, ptv::tone::s1) || equal(color, ptv::tone::s2));
        hui::gfx::DrawList list;
        ptv::widgets::draw_problem(list, set, 100, 100, 600, "That address cannot be used",
                                   surface);
        ASSERT_FALSE(list.instances().empty());
        EXPECT_TRUE(same(list.instances().front().color_top, color));
    }
    hui::gfx::DrawList corner;
    ptv::widgets::draw_corner(corner, set, {"Couldn't refresh", true}, 1824, 136, 0, true);
    ASSERT_FALSE(corner.instances().empty());
    EXPECT_TRUE(same(corner.instances().front().color_top, ptv::tone::s1));
}

TEST(Field, AMessageTurnsTheUnderlineAndAddsItsLine)
{
    const auto &set = fonts().fonts;
    ptv::widgets::FieldView field{"Server address", "http://provider.example", std::nullopt};
    const float plain = ptv::widgets::field_height(field);
    hui::gfx::DrawList calm;
    ptv::widgets::draw_field(calm, set, 100, 100, 800, field);
    field.message = ptv::widgets::FieldMessage{"That server address cannot be used"};
    EXPECT_GT(ptv::widgets::field_height(field), plain);
    hui::gfx::DrawList refused;
    ptv::widgets::draw_field(refused, set, 100, 100, 800, field);
    const auto has = [](const hui::gfx::DrawList &list, const ptv::Color &color)
    {
        for (const auto &instance : list.instances())
            if (same(instance.color_top, color) &&
                instance.rect[3] == ptv::metric::field_error_line)
                return true;
        return false;
    };
    EXPECT_TRUE(has(refused, ptv::tone::field_error));
    EXPECT_FALSE(has(calm, ptv::tone::field_error));
    EXPECT_TRUE(has(calm, ptv::tone::line));
}

// The PIN's keyboard says a refusal in its title: within the console's 47 UTF-16 units.
TEST(Field, PinReasonsFitTheKeyboardTitle)
{
    const auto units = [](const std::string &text)
    {
        std::size_t count = 0;
        for (std::size_t i = 0; i < text.size(); ++i)
        {
            const auto c = static_cast<unsigned char>(text[i]);
            if ((c & 0xc0) != 0x80)
                count += c >= 0xf0 ? 2 : 1;
        }
        return count;
    };
    each_language(
        [&](unsigned language)
        {
            for (NoticeCode code :
                 {NoticeCode::pin_length, NoticeCode::pin_mismatch, NoticeCode::pin_refused})
            {
                const std::string title = notice(code).title;
                EXPECT_LE(units(title), 47u) << language << ": " << title;
            }
        });
}


TEST(Corner, OfflineWhileRefreshingSaysOffline)
{
    MessageState state;
    Messages messages(state);
    messages.update(health(true, 1, true), 0);
    messages.update(health(true, 1, true), 1'000);
    EXPECT_EQ(messages.corner(), Corner::offline); // the trouble outranks the work
}

TEST(Corner, FlappingNeverFlashes)
{
    MessageState state;
    Messages messages(state);
    // A refresh that starts and ends every 300 ms never stays a second: nothing shows.
    for (std::uint64_t now = 0; now < 5'000; now += 300)
    {
        messages.update(health((now / 300) % 2 == 0), now);
        EXPECT_EQ(messages.corner(), Corner::none) << now;
    }
}

TEST(Corner, ASuccessEndsCouldntRefresh)
{
    MessageState state;
    Messages messages(state);
    messages.update(health(false, 1), 0);
    messages.update(health(false, 1), 1'000);
    ASSERT_EQ(messages.corner(), Corner::refresh_failed);
    messages.update(health(false, 1, false, 1), 2'000);
    messages.update(health(false, 1, false, 1), 3'000);
    EXPECT_EQ(messages.corner(), Corner::none);
}

TEST(Corner, WithNoRoomNoPillIsDrawn)
{
    const auto &set = fonts().fonts;
    hui::gfx::DrawList list;
    ptv::widgets::draw_corner(list, set, {"Couldn't refresh", true}, 400.0f, 100.0f, 0.0f, true,
                              90.0f);
    EXPECT_TRUE(list.instances().empty());
    EXPECT_FALSE(ptv::widgets::corner_fits(set, {"Couldn't refresh", true}, 90.0f));
}

TEST(Corner, AFailureThenASuccessInOneUpdateEndsClear)
{
    MessageState state;
    Messages messages(state);
    SourcesHealthView view;
    view.finished = 2; // one failed, the next worked, both between two frames
    view.failed = false;
    messages.update(view, 0);
    messages.update(view, 2'000);
    EXPECT_EQ(messages.corner(), Corner::none);
    view.finished = 3;
    view.failed = true;
    messages.update(view, 3'000);
    messages.update(view, 4'000);
    EXPECT_EQ(messages.corner(), Corner::refresh_failed);
}

TEST(Toast, IsTimedFromTheFrameAfterItIsSaid)
{
    // Said by one menu just before playback; the next menu, a minute on, still shows it.
    MessageState state;
    {
        Messages before(state);
        before.update(health(), 1'000);
        before.route(notice(NoticeCode::sleep_finished));
    }
    Messages after(state);
    after.update(health(), 61'000);
    ASSERT_TRUE(after.toast());
    EXPECT_EQ(after.toast()->text, "Sleep timer finished");
    EXPECT_EQ(after.toast()->age, 0.0f);
    after.update(health(), 61'000 + Messages::kToastMs - 1);
    EXPECT_TRUE(after.toast());
    after.update(health(), 61'000 + Messages::kToastMs);
    EXPECT_FALSE(after.toast());
    // A backup's result, said before the restarted menu's first frame.
    Messages restarted(state);
    restarted.storage_done({ptv::StorageResult::backed_up, {}});
    restarted.update(health(), 200'000);
    ASSERT_TRUE(restarted.toast());
    EXPECT_EQ(restarted.toast()->text, "Backup saved to USB");
}

std::vector<std::string> drain(Messages &messages)
{
    std::vector<std::string> titles;
    while (const auto shown = messages.blocking())
    {
        titles.push_back(shown->title);
        messages.answered();
    }
    return titles;
}

TEST(DialogQueue, TwoArriveAndAreShownInTurn)
{
    MessageState state;
    Messages messages(state);
    messages.block("First", "One.");
    messages.block("Second", "Two.");
    EXPECT_EQ(messages.blocking()->title, "First");
    messages.answered(); // Back
    EXPECT_EQ(messages.blocking()->title, "Second");
    messages.answered();
    EXPECT_FALSE(messages.blocking());
}

TEST(DialogQueue, OneAlreadyWaitingIsNotAddedAgain)
{
    MessageState state;
    Messages messages(state);
    messages.block("First", "One.");
    messages.block("Second", "Two.");
    messages.block("First", "One.");
    EXPECT_EQ(drain(messages), (std::vector<std::string>{"First", "Second"}));
}

TEST(DialogQueue, OverflowDropsTheOldestBackOnly)
{
    MessageState state;
    Messages messages(state);
    auto reminder = notice(NoticeCode::programme_starting);
    reminder.title = "Reminder";
    reminder.channel = "c01";
    messages.route(reminder);
    for (int i = 0; i < 4; ++i)
        messages.block("Problem " + std::to_string(i), "It failed.");
    const auto titles = drain(messages);
    ASSERT_EQ(titles.size(), Messages::kMaxDialogs);
    EXPECT_EQ(titles.front(), "Reminder"); // Watch is never dropped
    EXPECT_EQ(titles[1], "Problem 1");     // the oldest that only closes went
}

TEST(DialogQueue, OneThatCameByItselfStartsOnBack)
{
    MessageState state;
    Messages messages(state);
    auto reminder = notice(NoticeCode::programme_starting);
    reminder.channel = "c01";
    messages.route(reminder);
    auto shown = messages.blocking();
    ASSERT_TRUE(shown);
    EXPECT_TRUE(shown->unprompted);
    ASSERT_EQ(shown->verbs.size(), 2u);
    EXPECT_EQ(shown->verbs[shown->focus].verb, ptv::widgets::Verb::back);
    messages.answered();
    // Asked for by a press: Unlock, the likely answer, has the focus.
    messages.route(notice(NoticeCode::pin_required));
    shown = messages.blocking();
    ASSERT_TRUE(shown);
    EXPECT_FALSE(shown->unprompted);
    EXPECT_EQ(shown->verbs[shown->focus].verb, ptv::widgets::Verb::unlock);
    EXPECT_EQ(shown->body, "This needs the parent PIN.");
    // Unlocked elsewhere: it has nothing left to do.
    messages.drop_unlock();
    EXPECT_FALSE(messages.blocking());
}

TEST(DialogQueue, AReminderLosesWatchWithItsSourceAndGoesWithItsProgramme)
{
    MessageState state;
    Messages messages(state);
    auto reminder = notice(NoticeCode::programme_starting);
    reminder.channel = "c01";
    reminder.source = 7;
    reminder.ends_unix = 5'000;
    messages.route(reminder);
    messages.expire(4'000, 7);
    auto shown = messages.blocking();
    ASSERT_TRUE(shown);
    ASSERT_EQ(shown->verbs.size(), 2u);
    const auto serial = shown->serial;
    // Another source in use: Watch would play the wrong list; the reminder itself stays.
    messages.expire(4'000, 8);
    shown = messages.blocking();
    ASSERT_TRUE(shown);
    ASSERT_EQ(shown->verbs.size(), 1u);
    EXPECT_EQ(shown->verbs[0].verb, ptv::widgets::Verb::back);
    EXPECT_EQ(shown->focus, 0u);
    EXPECT_NE(shown->serial, serial); // shown again as it now is
    messages.expire(5'000, 8);
    EXPECT_FALSE(messages.blocking());
}

TEST(DialogQueue, TwoRecordingsFailingAlikeAreTwoDialogs)
{
    MessageState state;
    Messages messages(state);
    for (const std::int64_t job : {1, 2, 2})
    {
        auto failed = notice(NoticeCode::recording_failed);
        failed.job = job;
        messages.route(failed);
    }
    ASSERT_TRUE(messages.blocking());
    EXPECT_EQ(messages.blocking()->job, 1);
    messages.answered();
    ASSERT_TRUE(messages.blocking());
    EXPECT_EQ(messages.blocking()->job, 2);
    messages.answered();
    EXPECT_FALSE(messages.blocking()); // the same job twice is said once
}

TEST(NoticeRoutes, RecordingTroubleOffersTheJobs)
{
    for (const auto code : {NoticeCode::recording_failed, NoticeCode::recording_not_started})
        EXPECT_EQ(ptv::notice_route(code).pattern, Pattern::dialog_choose);
}

TEST(NoticeRoutes, AListNotSavedIsNoConfirmation)
{
    MessageState state;
    Messages messages(state);
    auto updated = notice(NoticeCode::list_updated, true);
    updated.level = ptv::Level::warning; // downloaded, but not saved
    EXPECT_EQ(messages.route(updated), Pattern::sources_row);
    EXPECT_FALSE(messages.toast());
}

TEST(NoticeRoutes, NotesStayOnTheirSourcesRow)
{
    MessageState state;
    Messages messages(state);
    auto full = notice(NoticeCode::too_many_channels);
    full.source = 3;
    messages.route(full);
    messages.route(notice(NoticeCode::library_unreadable));
    EXPECT_EQ(messages.sources_notes(3).size(), 1u);
    EXPECT_EQ(messages.sources_notes(0).size(), 1u); // the app's own files: beside the title
    auto updated = notice(NoticeCode::list_updated);
    updated.source = 3;
    messages.route(updated); // a new list: its old notes go
    EXPECT_TRUE(messages.sources_notes(3).empty());
    EXPECT_EQ(messages.sources_notes(0).size(), 1u);
}

TEST(Toast, TheObjectIsIsolatedInRightToLeft)
{
    MessageState state;
    Messages messages(state);
    messages.confirm(ToastCode::added_favorite, "Channel 01");
    ptv::set_interface_language(8); // Arabic
    const auto toast = messages.toast();
    ptv::set_interface_language(1);
    ASSERT_TRUE(toast);
    EXPECT_NE(toast->object, "Channel 01");
    EXPECT_NE(toast->object.find("Channel 01"), std::string::npos);
}

} // namespace
