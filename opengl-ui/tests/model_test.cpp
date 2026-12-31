// ProsperoTV - Tests of the app's logic against the PC's stand-in console.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later

#include "tv/category_path.hpp"
#include "tv/channel_text.hpp"
#include "host_platform.hpp"
#include "ui_thread_check.hpp"
#include "large_list.hpp"
#include "tv/model.hpp"
#include "tv/source_identity.hpp"
#include "tv/playback_osd.hpp"
#include "tv/remote_input.hpp"
#include "iptv_input.h"

#include "typing.hpp"
#include <gtest/gtest.h>
#include <type_traits>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace
{

namespace fs = std::filesystem;

// Twelve channels, written the way public playlists write them.
constexpr const char *kPlaylist =
    "#EXTM3U\n"
    "#EXTINF:-1 tvg-id=\"a.us\" tvg-country=\"US\" tvg-language=\"English\" "
    "group-title=\"News\",Alder News (1080p)\n"
    "https://streams.example.invalid/alder/index.m3u8\n"
    "#EXTINF:-1 tvg-id=\"b.us\" tvg-country=\"US\" tvg-language=\"English\" "
    "group-title=\"Sports\",Bramble Sport (720p) [Not 24/7]\n"
    "https://streams.example.invalid/bramble/index.m3u8\n"
    "#EXTINF:-1 tvg-id=\"c.de\" tvg-country=\"DE\" tvg-language=\"German\" "
    "group-title=\"Kids\",Clover Kids (576p)\n"
    "https://streams.example.invalid/clover/index.m3u8\n"
    "#EXTINF:-1 tvg-id=\"d.de\" tvg-country=\"DE\" tvg-language=\"German\" "
    "group-title=\"General\",Dune One\n"
    "https://streams.example.invalid/dune/index.m3u8\n"
    "#EXTINF:-1 tvg-id=\"e.fr\" tvg-country=\"FR\" tvg-language=\"French\" "
    "group-title=\"Movies\",Ember Max (2160p)\n"
    "https://streams.example.invalid/ember/index.m3u8\n"
    "#EXTINF:-1 tvg-id=\"f.fr\" tvg-country=\"FR\" tvg-language=\"French\" "
    "group-title=\"News\",Fern 24 (1080p) [Geo-blocked]\n"
    "https://streams.example.invalid/fern/index.m3u8\n"
    "#EXTINF:-1 tvg-id=\"g.us\" tvg-country=\"US\" tvg-language=\"English\" "
    "group-title=\"Music\",Granite Live (720p)\n"
    "https://streams.example.invalid/granite/index.m3u8\n"
    "#EXTINF:-1 tvg-id=\"h.us\" tvg-country=\"US\" tvg-language=\"Spanish\" "
    "group-title=\"General\",Harbor Two (480p)\n"
    "https://streams.example.invalid/harbor/index.m3u8\n"
    "#EXTINF:-1 tvg-id=\"i.es\" tvg-country=\"ES\" tvg-language=\"Spanish\" "
    "group-title=\"Sports\",Iris Sport (1080p)\n"
    "https://streams.example.invalid/iris/index.m3u8\n"
    "#EXTINF:-1 tvg-id=\"j.es\" tvg-country=\"ES\" tvg-language=\"Spanish\" "
    "group-title=\"Kids\",Juniper Kids\n"
    "https://streams.example.invalid/juniper/index.m3u8\n"
    "#EXTINF:-1 tvg-id=\"k.gb\" tvg-country=\"GB\" tvg-language=\"English\" "
    "group-title=\"Documentary\",Kestrel World (1080p)\n"
    "https://streams.example.invalid/kestrel/index.m3u8\n"
    "#EXTINF:-1 tvg-id=\"l.gb\" tvg-country=\"GB\" tvg-language=\"English\" "
    "group-title=\"General\",Linden Plus (720p)\n"
    "https://streams.example.invalid/linden/index.m3u8\n";

class ModelTest : public UiThreadChecked
{
  protected:
    void SetUp() override
    {
        host::reset();
        now_ = static_cast<std::uint64_t>(std::time(nullptr));
        char pattern[] = "/tmp/prosperotv-model-XXXXXX";
        dir_ = mkdtemp(pattern);
        playlist_ = dir_ + "/playlist.m3u";
        std::ofstream(playlist_) << kPlaylist;
        host::set_network(true, playlist_);
        host::add_playlist_source(dir_);
    }

    void TearDown() override
    {
        std::error_code error;
        fs::remove_all(dir_, error);
    }

    // Polls until the download is over (two seconds at most).
    static bool settle(ptv::Model &model)
    {
        for (int i = 0; i < 400; ++i)
        {
            model.poll();
            if (!model.refreshing() && !model.reading())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }

    // The same for a list that takes its time: three minutes at most, and
    // the most channels the download said it had read on the way.
    static bool settle_large(ptv::Model &model, unsigned *most = nullptr)
    {
        for (int i = 0; i < 36000; ++i)
        {
            model.poll();
            if (!model.refreshing() && !model.reading())
                return true;
            if (most != nullptr && model.refresh_progress() > *most)
                *most = model.refresh_progress();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }

    // A model with the twelve channels loaded and saved.
    void load(ptv::Model &model)
    {
        ASSERT_TRUE(model.open());
        ASSERT_TRUE(settle(model));
        ASSERT_TRUE(model.has_catalog());
        model.take_notices();
    }

    static unsigned index_of(const ptv::Model &model, const char *id)
    {
        for (unsigned index = 0; index < model.channel_count(); ++index)
            if (model.channel(index).tvg_id == id)
                return index;
        ADD_FAILURE() << "no channel " << id;
        return 0;
    }

    std::string dir_;
    std::string playlist_;
    std::uint64_t now_ = 0;
};

TEST_F(ModelTest, SaysWhichScriptsAListIsWrittenIn)
{
    {
        ptv::Model model(dir_);
        load(model);
        EXPECT_FALSE(model.uses_east_asian());
        EXPECT_FALSE(model.uses_korean());
    }
    // The same list with one Chinese name and one Korean group.
    std::ofstream(playlist_, std::ios::app)
        << "#EXTINF:-1 tvg-id=\"z.cn\" group-title=\"News\",CCTV-5 \xE9\xAB\x98\xE6\xB8\x85\n"
        << "https://streams.example.invalid/cctv5/index.m3u8\n";
    {
        fs::remove_all(dir_ + "/cache");
        ptv::Model model(dir_ + "/second");
        fs::create_directories(dir_ + "/second");
        host::add_playlist_source(dir_ + "/second");
        load(model);
        EXPECT_TRUE(model.uses_east_asian());
        EXPECT_FALSE(model.uses_korean());
    }
    std::ofstream(playlist_, std::ios::app)
        << "#EXTINF:-1 tvg-id=\"y.kr\" group-title=\"\xEB\x89\xB4\xEC\x8A\xA4\",YTN\n"
        << "https://streams.example.invalid/ytn/index.m3u8\n";
    {
        ptv::Model model(dir_ + "/third");
        fs::create_directories(dir_ + "/third");
        host::add_playlist_source(dir_ + "/third");
        load(model);
        EXPECT_TRUE(model.uses_east_asian());
        EXPECT_TRUE(model.uses_korean());
    }
}

TEST_F(ModelTest, FirstOpenDownloadsSavesAndSaysSo)
{
    ptv::Model model(dir_);
    ASSERT_TRUE(model.open());
    EXPECT_FALSE(model.has_catalog());
    EXPECT_TRUE(model.refreshing());
    EXPECT_EQ(model.level(), ptv::Level::busy);
    EXPECT_EQ(model.health(iptv::SourceKind::Custom), ptv::SourceHealth::refreshing);

    ASSERT_TRUE(settle(model));
    EXPECT_TRUE(model.has_catalog());
    EXPECT_EQ(model.channel_count(), 12u);
    EXPECT_EQ(model.visible_count(), 12u);
    EXPECT_EQ(model.level(), ptv::Level::ready);
    EXPECT_EQ(model.health(iptv::SourceKind::Custom), ptv::SourceHealth::ready);
    EXPECT_FALSE(model.catalog_failed());
    EXPECT_TRUE(fs::exists(dir_ + "/prosperotv-custom-catalog.sqlite3"));
    const std::vector<ptv::Notice> notices = model.take_notices();
    ASSERT_EQ(notices.size(), 1u);
    EXPECT_EQ(notices[0].title, "Channel list updated");
    EXPECT_EQ(notices[0].body, "12 channels");
    EXPECT_TRUE(model.take_notices().empty());
    model.close();
}

TEST_F(ModelTest, AFreshSavedCopyIsNotDownloadedAgain)
{
    {
        ptv::Model first(dir_);
        load(first);
        first.close();
    }
    const int before = host::fetch_count();
    host::set_unix_time(now_ + 3600);
    ptv::Model model(dir_);
    ASSERT_TRUE(model.open());
    EXPECT_TRUE(model.has_catalog());
    EXPECT_EQ(model.channel_count(), 12u);
    EXPECT_FALSE(model.refreshing());
    EXPECT_EQ(host::fetch_count(), before);
    EXPECT_EQ(model.health(iptv::SourceKind::Custom), ptv::SourceHealth::cached);
    model.close();
}

TEST_F(ModelTest, AnOldSavedCopyShowsAtOnceAndIsDownloadedAgain)
{
    {
        ptv::Model first(dir_);
        load(first);
        first.close();
    }
    host::set_unix_time(now_ + 25 * 3600);
    ptv::Model model(dir_);
    ASSERT_TRUE(model.open());
    EXPECT_TRUE(model.has_catalog());
    EXPECT_TRUE(model.refreshing());
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(model.health(iptv::SourceKind::Custom), ptv::SourceHealth::ready);
    model.close();
}

TEST_F(ModelTest, OfflineWithASavedCopyKeepsBrowsing)
{
    {
        ptv::Model first(dir_);
        load(first);
        first.close();
    }
    host::set_unix_time(now_ + 25 * 3600);
    host::set_network(false, "");
    ptv::Model model(dir_);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle(model));
    EXPECT_TRUE(model.has_catalog());
    EXPECT_FALSE(model.catalog_failed());
    EXPECT_EQ(model.level(), ptv::Level::warning);
    EXPECT_EQ(model.health(iptv::SourceKind::Custom), ptv::SourceHealth::stale);
    const std::vector<ptv::Notice> notices = model.take_notices();
    ASSERT_EQ(notices.size(), 1u);
    EXPECT_EQ(notices[0].level, ptv::Level::warning);
    model.close();
}

TEST_F(ModelTest, OfflineWithNothingSavedSaysWhyAndCanRetry)
{
    host::set_network(false, "");
    ptv::Model model(dir_);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle(model));
    EXPECT_FALSE(model.has_catalog());
    EXPECT_TRUE(model.catalog_failed());
    EXPECT_FALSE(model.catalog_error().empty());
    EXPECT_EQ(model.level(), ptv::Level::error);
    EXPECT_EQ(model.health(iptv::SourceKind::Custom), ptv::SourceHealth::error);

    host::set_network(true, playlist_);
    model.refresh();
    EXPECT_FALSE(model.catalog_failed());
    ASSERT_TRUE(settle(model));
    EXPECT_TRUE(model.has_catalog());
    model.close();
}

TEST_F(ModelTest, GroupsCountAndNarrowTheList)
{
    ptv::Model model(dir_);
    load(model);
    EXPECT_EQ(model.group_size(ptv::Group::all), 12u);
    EXPECT_EQ(model.group_size(ptv::Group::news), 2u);
    EXPECT_EQ(model.group_size(ptv::Group::sports), 2u);
    EXPECT_EQ(model.group_size(ptv::Group::kids), 2u);
    EXPECT_EQ(model.group_size(ptv::Group::favorites), 0u);
    EXPECT_EQ(model.group_size(ptv::Group::recent), 0u);

    const unsigned before = model.revision();
    model.set_group(ptv::Group::sports);
    EXPECT_NE(model.revision(), before);
    ASSERT_EQ(model.visible_count(), 2u);
    EXPECT_EQ(model.channel(model.visible(0)).tvg_id, "b.us");
    EXPECT_EQ(model.channel(model.visible(1)).tvg_id, "i.es");
    EXPECT_EQ(model.position_of(model.channel(model.visible(1)).id), 1);
    EXPECT_EQ(model.position_of("nothing"), -1);
    model.close();
}

TEST_F(ModelTest, FavoritesAreSavedAndShapeTheirOwnList)
{
    ptv::Model model(dir_);
    load(model);
    const unsigned dune = index_of(model, "d.de");
    EXPECT_EQ(model.toggle_favorite(dune), ptv::Model::Starred::added);
    EXPECT_TRUE(model.is_favorite(model.channel(dune)));
    EXPECT_EQ(model.group_size(ptv::Group::favorites), 1u);
    EXPECT_EQ(model.visible_count(), 12u);

    model.set_group(ptv::Group::favorites);
    ASSERT_EQ(model.visible_count(), 1u);
    EXPECT_EQ(model.visible(0), dune);
    EXPECT_EQ(model.toggle_favorite(dune), ptv::Model::Starred::removed);
    EXPECT_EQ(model.visible_count(), 0u);
    EXPECT_EQ(model.toggle_favorite(dune), ptv::Model::Starred::added);
    model.close();

    // Another launch reads the list back.
    ptv::Model again(dir_);
    ASSERT_TRUE(again.open());
    EXPECT_EQ(again.group_size(ptv::Group::favorites), 1u);
    again.close();
}

TEST_F(ModelTest, SearchAndFiltersCombine)
{
    ptv::Model model(dir_);
    load(model);
    ASSERT_EQ(model.countries().size(), 5u);
    EXPECT_EQ(model.countries()[0].value, "US");
    EXPECT_EQ(model.countries()[0].count, 4u);
    EXPECT_FALSE(model.filtering());

    model.set_query("sport");
    EXPECT_TRUE(model.filtering());
    EXPECT_EQ(model.visible_count(), 2u);
    model.set_country("ES");
    ASSERT_EQ(model.visible_count(), 1u);
    EXPECT_EQ(model.channel(model.visible(0)).tvg_id, "i.es");
    model.set_quality(ptv::kQualityHd);
    EXPECT_EQ(model.visible_count(), 0u);

    model.clear_filters();
    EXPECT_FALSE(model.filtering());
    EXPECT_EQ(model.visible_count(), 12u);

    model.set_quality(ptv::kQualityFullHd);
    EXPECT_EQ(model.visible_count(), 4u);
    model.set_quality(ptv::kQualityAny);
    model.set_language("German");
    EXPECT_EQ(model.visible_count(), 2u);
    model.set_category("Kids");
    EXPECT_EQ(model.visible_count(), 1u);
    model.close();
}

TEST_F(ModelTest, TheKeyboardAnswersTheSearch)
{
    ptv::Model model(dir_);
    ptv::TextInput keys(model);
    load(model);
    ASSERT_TRUE(model.ask_query());
    test::typing_frame(keys, model); // the App's frame opens what the Model asks
    EXPECT_EQ(host::keyboard_requests(), 1);
    EXPECT_EQ(model.visible_count(), 12u);
    host::set_keyboard_text("kids");
    test::typing_frame(keys, model);
    EXPECT_EQ(model.query(), "kids");
    EXPECT_EQ(model.visible_count(), 2u);
    model.close();
}

TEST_F(ModelTest, PlayingQueuesTheAddressesAndRemembersTheChannel)
{
    ptv::Model model(dir_);
    load(model);
    const unsigned ember = index_of(model, "e.fr");
    ptv::PlayRequest request;
    EXPECT_FALSE(model.take_play_request(&request));
    ASSERT_TRUE(model.play(ember));
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_FALSE(model.take_play_request(&request));
    EXPECT_EQ(request.channel_name, "Ember Max (2160p)");
    ASSERT_EQ(request.urls.size(), 1u);
    EXPECT_EQ(request.urls[0], "https://streams.example.invalid/ember/index.m3u8");
    EXPECT_FALSE(request.reconnect_live);
    EXPECT_TRUE(request.live);
    EXPECT_TRUE(model.is_recent(model.channel(ember)));
    model.close();

    // The menu reopens after the channel: the catalog is still there.
    const int before = host::fetch_count();
    ASSERT_TRUE(model.open());
    EXPECT_TRUE(model.has_catalog());
    EXPECT_EQ(model.group_size(ptv::Group::recent), 1u);
    EXPECT_EQ(host::fetch_count(), before);
    model.close();
}

TEST_F(ModelTest, AChannelThatFailedCanBeTriedAgain)
{
    ptv::Model model(dir_);
    load(model);
    const unsigned fern = index_of(model, "f.fr");
    const std::string id(model.channel(fern).id);
    EXPECT_EQ(model.failure(), nullptr);
    model.report_playback_failure(id.c_str(), "Fern 24", -3, 2, "The server refused the stream.");
    ASSERT_NE(model.failure(), nullptr);
    EXPECT_TRUE(model.failure()->can_retry);
    EXPECT_EQ(model.failure()->attempts, 2u);
    EXPECT_EQ(model.failure()->reason, "The server refused the stream.");

    ASSERT_TRUE(model.retry_failure());
    EXPECT_EQ(model.failure(), nullptr);
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.channel_id, id);

    model.report_playback_failure("gone", "", -1, 1, "");
    ASSERT_NE(model.failure(), nullptr);
    EXPECT_FALSE(model.failure()->can_retry);
    EXPECT_EQ(model.failure()->channel_name, "this channel");
    EXPECT_FALSE(model.failure()->reason.empty());
    model.dismiss_failure();
    EXPECT_EQ(model.failure(), nullptr);
    model.close();
}

TEST_F(ModelTest, APlaylistAddressIsTypedSavedAndUsed)
{
    // A console with no source yet: no list of its own is downloaded.
    const std::string fresh = dir_ + "/fresh";
    fs::create_directories(fresh);
    ptv::Model model(fresh);
    ptv::TextInput keys(model);
    ASSERT_TRUE(model.open());
    EXPECT_FALSE(model.refreshing());
    EXPECT_FALSE(model.has_catalog());
    EXPECT_EQ(host::fetch_count(), 0);
    EXPECT_EQ(model.active_source(), iptv::SourceKind::BuiltIn);
    EXPECT_FALSE(model.is_set_up(iptv::SourceKind::BuiltIn));
    model.take_notices();
    EXPECT_FALSE(model.is_set_up(iptv::SourceKind::Custom));
    EXPECT_EQ(model.health(iptv::SourceKind::Custom), ptv::SourceHealth::empty);

    // Choosing a source that is not set up opens its form.
    model.use_source(iptv::SourceKind::Custom);
    test::typing_frame(keys, model);
    EXPECT_EQ(host::keyboard_requests(), 1);
    EXPECT_EQ(host::keyboard_title(), "Playlist address");
    host::set_keyboard_text("not an address");
    test::typing_frame(keys, model);
    EXPECT_FALSE(model.is_set_up(iptv::SourceKind::Custom));
    // Said on the step, which is asked again with what was typed; no notice.
    EXPECT_TRUE(model.take_notices().empty());
    EXPECT_EQ(model.form().error(), ptv::NoticeCode::field_needs_scheme);
    host::KeyboardPrompt asked{};
    ASSERT_TRUE(host::keyboard_prompt(&asked));
    EXPECT_EQ(asked.title, "Playlist: Start with http:// or https://");
    EXPECT_EQ(asked.initial, "not an address");

    host::set_keyboard_text("https://lists.example.invalid/mine.m3u");
    test::typing_frame(keys, model);
    EXPECT_FALSE(model.form().open());
    EXPECT_EQ(model.custom_url(), "https://lists.example.invalid/mine.m3u");
    EXPECT_EQ(model.active_source(), iptv::SourceKind::Custom);
    EXPECT_TRUE(model.refreshing());
    EXPECT_FALSE(model.has_catalog());
    ASSERT_TRUE(settle(model));
    EXPECT_TRUE(model.has_catalog());
    EXPECT_EQ(model.health(iptv::SourceKind::Custom), ptv::SourceHealth::ready);
    EXPECT_TRUE(fs::exists(fresh + "/prosperotv-custom-catalog.sqlite3"));
    model.close();

    // The next launch starts on that source.
    ptv::Model again(fresh);
    ASSERT_TRUE(again.open());
    EXPECT_EQ(again.active_source(), iptv::SourceKind::Custom);
    EXPECT_TRUE(again.has_catalog());
    again.close();
}

TEST_F(ModelTest, AnEarlierChoiceOfTheThirdPartyListGivesWayToASourceSetUp)
{
    // As an earlier version left it: the third-party list's address in the
    // first slot, and that slot chosen.
    const auto earlier = [](const std::string &dir)
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource old;
        old.id = 1;
        old.kind = 0;
        old.name = "Public catalog";
        old.url = "https://catalog.example.invalid/index.m3u";
        ASSERT_TRUE(library.save_source(&old));
        ASSERT_TRUE(library.select_source(1));
    };
    earlier(dir_);
    {
        ptv::Model model(dir_);
        load(model);
        EXPECT_EQ(model.active_source(), iptv::SourceKind::Custom);
        EXPECT_EQ(model.selected_source_id(), 2);
        ASSERT_NE(model.saved_source(1), nullptr);
        EXPECT_TRUE(model.saved_source(1)->url.empty());
        std::string phone;
        ASSERT_EQ(model.remote_sources("", phone), 200);
        EXPECT_EQ(phone.find("{\"id\":1,"), std::string::npos);
        EXPECT_EQ(phone.find("catalog.example.invalid"), std::string::npos);
        for (const auto &request : host::requests())
            EXPECT_EQ(request.url, host::kPlaylistUrl);
        model.close();
    }

    // With nothing else set up there is nothing to download.
    const std::string bare = dir_ + "/bare";
    fs::create_directories(bare);
    earlier(bare);
    const int fetches = host::fetch_count();
    ptv::Model model(bare);
    ASSERT_TRUE(model.open());
    EXPECT_FALSE(model.refreshing());
    EXPECT_FALSE(model.has_catalog());
    EXPECT_EQ(host::fetch_count(), fetches);
    EXPECT_FALSE(model.is_set_up(model.active_source()));
    model.use_saved_source(1);
    EXPECT_FALSE(model.refreshing());
    EXPECT_EQ(host::fetch_count(), fetches);
    model.close();
}

TEST_F(ModelTest, EverySavePathKeepsAnEditedPrimaryAddressAndItsIdentity)
{
    std::uint64_t identity = 0;
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir_ + "/prosperotv-library.sqlite3"));
        ptv::SavedSource panel{5,        2,        "Panel", "https://one.example.invalid",
                               "viewer", "secret", {},      ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&panel));
        std::vector<ptv::SourceHost> hosts(2);
        hosts[0].url = panel.url;
        hosts[1].url = "https://two.example.invalid";
        ASSERT_TRUE(library.save_hosts(panel.id, hosts));
        ASSERT_TRUE(library.save_account_info(panel.id, {1900000000, 2, 1800000000}));
        ptv::SavedSource portal{6,
                                3,
                                "Portal",
                                "https://portal.example.invalid/c/",
                                {},
                                {},
                                "00:1A:79:12:34:56",
                                ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&portal));
        identity = panel.fingerprint;
    }
    ptv::Model model(dir_);
    ptv::TextInput keys(model);
    load(model);
    const auto expect_primary = [&](std::int64_t id, const std::string &url)
    {
        const auto *source = model.saved_source(id);
        ASSERT_NE(source, nullptr);
        EXPECT_EQ(source->url, url);
        ASSERT_FALSE(source->hosts.empty());
        EXPECT_EQ(source->hosts[0].url, url);
        EXPECT_TRUE(source->hosts[0].enabled);
    };
    const auto answer = [&](const char *title, const char *text)
    {
        test::typing_frame(keys, model);
        test::typing_frame(keys, model);
        EXPECT_EQ(host::keyboard_title(), title);
        host::set_keyboard_text(text);
        test::typing_frame(keys, model);
    };

    // The TV form edits the address: the backup, account details and identity stay.
    model.edit_saved_source(5);
    answer("Xtream server (1 of 3)", "https://form.example.invalid");
    answer("Xtream user name (2 of 3)", "viewer");
    answer("Xtream password (3 of 3)", "secret");
    ASSERT_TRUE(settle(model));
    expect_primary(5, "https://form.example.invalid");
    ASSERT_EQ(model.saved_source(5)->hosts.size(), 2u);
    EXPECT_EQ(model.saved_source(5)->hosts[1].url, "https://two.example.invalid");
    EXPECT_EQ(model.saved_source(5)->fingerprint, identity);
    EXPECT_EQ(model.saved_source(5)->account.checked_unix, 1800000000);

    // So does the phone.
    std::string output;
    EXPECT_EQ(
        model.remote_sources(
            R"({"operation":"save","id":5,"kind":2,"name":"Panel","url":"https://phone.example.invalid","username":"viewer","mac":"","schedule":2})",
            output),
        200)
        << output;
    ASSERT_TRUE(settle(model));
    expect_primary(5, "https://phone.example.invalid");
    EXPECT_EQ(model.saved_source(5)->fingerprint, identity);
    EXPECT_EQ(model.saved_source(5)->account.checked_unix, 1800000000);

    // The same account again, even at its backup address, is refused by name.
    model.take_notices();
    EXPECT_EQ(
        model.remote_sources(
            R"({"operation":"save","id":0,"kind":2,"name":"Again","url":"https://two.example.invalid","username":"viewer","password":"secret","mac":"","schedule":2})",
            output),
        500);
    const auto notices = model.take_notices();
    ASSERT_FALSE(notices.empty());
    EXPECT_NE(notices.back().body.find("already saved as Panel"), std::string::npos);
    EXPECT_EQ(model.saved_sources().size(), 6u);

    // A new password is a new identity and turns the backup off.
    model.edit_saved_source(5);
    answer("Xtream server (1 of 3)", "https://phone.example.invalid");
    answer("Xtream user name (2 of 3)", "viewer");
    answer("Xtream password (3 of 3)", "changed");
    ASSERT_TRUE(settle(model));
    const auto *changed = model.saved_source(5);
    ASSERT_NE(changed, nullptr);
    EXPECT_EQ(changed->fingerprint,
              iptv::XtreamSourceId({"https://phone.example.invalid", "viewer", "changed"}));
    ASSERT_EQ(changed->hosts.size(), 2u);
    EXPECT_FALSE(changed->hosts[1].enabled);
    EXPECT_EQ(changed->hosts[1].flags, ptv::kHostCredentialsChanged);
    EXPECT_EQ(changed->account.checked_unix, 0);

    // The portal's MAC step saves the new address with the new code.
    model.edit_saved_source(6);
    answer("Portal address (1 of 2)", "https://portal2.example.invalid/c/");
    answer("Portal MAC code (2 of 2)", "00:1A:79:12:34:57");
    ASSERT_TRUE(settle(model));
    const auto *portal = model.saved_source(6);
    ASSERT_NE(portal, nullptr);
    EXPECT_NE(portal->url.find("portal2.example.invalid"), std::string::npos);
    expect_primary(6, portal->url);
    EXPECT_EQ(portal->fingerprint, ptv::portal_fingerprint(portal->url, "00:1A:79:12:34:57"));

    // And the playlist form.
    model.edit_saved_source(2);
    test::typing_frame(keys, model);
    host::set_keyboard_text("https://lists.example.invalid/edited.m3u");
    test::typing_frame(keys, model);
    ASSERT_TRUE(settle(model));
    expect_primary(2, "https://lists.example.invalid/edited.m3u");
    EXPECT_EQ(model.saved_source(2)->hosts.size(), 1u);
    model.close();
}

TEST_F(ModelTest, TheAccountFormAsksThreeThings)
{
    ptv::Model model(dir_);
    ptv::TextInput keys(model);
    load(model);
    model.edit_source(iptv::SourceKind::Xtream);
    test::typing_frame(keys, model);
    EXPECT_EQ(host::keyboard_title(), "Xtream server (1 of 3)");
    host::set_keyboard_text("http://provider.example.invalid:8080");
    test::typing_frame(keys, model);
    test::typing_frame(keys, model);
    EXPECT_EQ(host::keyboard_title(), "Xtream user name (2 of 3)");
    host::set_keyboard_text("viewer");
    test::typing_frame(keys, model);
    test::typing_frame(keys, model);
    EXPECT_EQ(host::keyboard_title(), "Xtream password (3 of 3)");
    host::set_keyboard_text("secret");
    test::typing_frame(keys, model);
    EXPECT_TRUE(model.xtream_ready());
    EXPECT_EQ(model.active_source(), iptv::SourceKind::Xtream);
    // The stand-in network answers with a playlist, which is no account reply.
    ASSERT_TRUE(settle(model));
    EXPECT_FALSE(model.has_catalog());
    EXPECT_TRUE(model.catalog_failed());
    model.close();
}

TEST_F(ModelTest, SourcesCannotChangeWhileADownloadRuns)
{
    host::set_network(true, playlist_, 300);
    ptv::Model model(dir_);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(model.refreshing());
    model.use_source(iptv::SourceKind::Custom);
    EXPECT_EQ(host::keyboard_requests(), 0);
    const std::vector<ptv::Notice> notices = model.take_notices();
    ASSERT_EQ(notices.size(), 1u);
    EXPECT_EQ(notices[0].level, ptv::Level::warning);
    model.close();
}

TEST_F(ModelTest, ClosingStopsADownloadInProgress)
{
    host::set_network(true, playlist_, 5000);
    ptv::Model model(dir_);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(model.refreshing());
    const auto start = std::chrono::steady_clock::now();
    model.close();
    const auto took = std::chrono::steady_clock::now() - start;
    EXPECT_FALSE(model.refreshing());
    EXPECT_LT(std::chrono::duration_cast<std::chrono::milliseconds>(took).count(), 1500);
    EXPECT_FALSE(model.has_catalog());
    EXPECT_NE(model.health(iptv::SourceKind::Custom), ptv::SourceHealth::refreshing);

    // And the next session starts it again.
    host::set_network(true, playlist_, 0);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle(model));
    EXPECT_TRUE(model.has_catalog());
    model.close();
}

TEST_F(ModelTest, WithoutAKeyboardTheFormsSaySo)
{
    host::set_keyboard_available(false);
    ptv::Model model(dir_);
    load(model);
    EXPECT_FALSE(model.keyboard_ready());
    EXPECT_FALSE(model.ask_query());
    model.edit_source(iptv::SourceKind::Custom);
    EXPECT_EQ(host::keyboard_requests(), 0);
    EXPECT_EQ(model.take_notices().size(), 2u);
    model.close();
}

// ---- lists of the size large providers send ------------------------------------

TEST_F(ModelTest, AListOfMoreThanAHundredThousandChannelsIsBrowsedLikeAnyOther)
{
    constexpr unsigned kChannels = 120000;
    std::ofstream(playlist_) << large_list::playlist(kChannels);
    const std::uintmax_t file_bytes = fs::file_size(playlist_);
    ASSERT_GT(file_bytes, 24u * 1024u * 1024u);
    // The download arrives in pieces that end anywhere.
    host::set_network_piece(8191);
    {
        ptv::Model model(dir_);
        ASSERT_TRUE(model.open());
        unsigned most = 0;
        ASSERT_TRUE(settle_large(model, &most));
        ASSERT_TRUE(model.has_catalog());
        EXPECT_EQ(model.channel_count(), kChannels);
        EXPECT_EQ(model.visible_count(), kChannels);
        // While it ran it said how far it was; and it read the whole list.
        EXPECT_GT(most, 0u);
        EXPECT_LE(most, kChannels);
        EXPECT_EQ(model.refresh_progress(), 0u);
        EXPECT_EQ(host::delivered_bytes(), file_bytes);
        EXPECT_EQ(model.health(iptv::SourceKind::Custom), ptv::SourceHealth::ready);
        std::vector<ptv::Notice> notices = model.take_notices();
        // A list this long says it saves the channel history first, once.
        EXPECT_EQ(std::erase_if(notices, [](const ptv::Notice &notice)
                                { return notice.code == ptv::NoticeCode::saving_channel_list; }),
                  1u);
        ASSERT_EQ(notices.size(), 1u);
        EXPECT_EQ(notices[0].body, "120,000 channels");

        // The lists and their sizes.
        EXPECT_EQ(model.group_size(ptv::Group::all), kChannels);
        EXPECT_EQ(model.group_size(ptv::Group::sports), kChannels / 8);
        EXPECT_EQ(model.group_size(ptv::Group::news), kChannels / 8);
        EXPECT_EQ(model.group_size(ptv::Group::kids), kChannels / 8);
        ASSERT_EQ(model.countries().size(), 4u);
        EXPECT_EQ(model.countries()[0].count, kChannels / 4);
        EXPECT_EQ(model.categories().size(), ptv::Model::kFacetMax);
        EXPECT_EQ(model.categories()[0].count, kChannels / 8);

        // The order of the alphabet, the letters, and where a channel is.
        EXPECT_EQ(model.channel(model.visible(0)).name, "A-Net 000000 FHD");
        EXPECT_EQ(model.channel(model.visible(1)).name, "A-Net 000026 HD");
        EXPECT_EQ(model.channel(model.visible(kChannels - 1)).name, "Z-Net 119989");
        EXPECT_EQ(model.letter_start(0), -1);
        EXPECT_EQ(model.letter_start(1), 0);
        EXPECT_EQ(model.letter_start(2), static_cast<int>(large_list::share(kChannels, 26, 0)));
        EXPECT_EQ(model.letter_start(26),
                  static_cast<int>(kChannels - large_list::share(kChannels, 26, 25)));
        EXPECT_EQ(model.letter_at(kChannels - 1), 26);
        for (const unsigned position : {0u, 1u, 4616u, 60000u, kChannels - 1})
        {
            const unsigned index = model.visible(position);
            EXPECT_EQ(model.position_of(model.channel(index).id), static_cast<int>(position));
            EXPECT_EQ(model.number_of(index), position + 1);
        }
        EXPECT_EQ(model.position_of("nothing"), -1);
        ASSERT_TRUE(model.find(model.channel(77777).id).has_value());
        EXPECT_EQ(model.find(model.channel(77777).id)->tvg_id, "c77777.example");
        EXPECT_FALSE(model.find("nothing").has_value());

        // A search and the filters narrow it, alone and together.
        model.set_query("net 077777");
        ASSERT_EQ(model.visible_count(), 1u);
        EXPECT_EQ(model.channel(model.visible(0)).tvg_id, "c77777.example");
        model.set_query("fhd");
        EXPECT_EQ(model.visible_count(), kChannels / 5);
        model.set_query("");
        model.set_quality(ptv::kQualityHd);
        EXPECT_EQ(model.visible_count(), kChannels / 5);
        model.set_country("DE");
        EXPECT_EQ(model.visible_count(), kChannels / 20);
        model.set_category("News");
        EXPECT_EQ(model.visible_count(), 0u); // news is index 1 of 8, DE is 2 of 4
        model.clear_filters();
        model.set_group(ptv::Group::sports);
        ASSERT_EQ(model.visible_count(), kChannels / 8);
        EXPECT_EQ(model.channel(model.visible(0)).name, "A-Net 000000 FHD");
        const unsigned in_sports = model.visible(9000);
        EXPECT_EQ(model.position_of(model.channel(in_sports).id), 9000);
        model.set_group(ptv::Group::all);
        EXPECT_EQ(model.visible_count(), kChannels);

        // A favorite and a watched channel far down the list.
        const unsigned starred = model.visible(100000);
        const std::string starred_id(model.channel(starred).id);
        EXPECT_EQ(model.toggle_favorite(starred), ptv::Model::Starred::added);
        EXPECT_EQ(model.group_size(ptv::Group::favorites), 1u);
        model.set_group(ptv::Group::favorites);
        ASSERT_EQ(model.visible_count(), 1u);
        EXPECT_EQ(model.visible(0), starred);
        EXPECT_EQ(model.position_of(starred_id), 0);
        model.set_group(ptv::Group::all);
        ASSERT_TRUE(model.play(model.visible(110000)));
        ptv::PlayRequest request;
        ASSERT_TRUE(model.take_play_request(&request));
        EXPECT_EQ(request.urls.size(), 1u);
        model.close();

        // The menu reopens after the channel: nothing is read again.
        const int fetches = host::fetch_count();
        ASSERT_TRUE(model.open());
        EXPECT_EQ(model.channel_count(), kChannels);
        EXPECT_EQ(model.group_size(ptv::Group::recent), 1u);
        EXPECT_EQ(host::fetch_count(), fetches);
        model.close();
    }

    // The next launch opens from the copy saved on the console.
    const int fetches = host::fetch_count();
    host::set_unix_time(now_ + 3600);
    ptv::Model again(dir_);
    ASSERT_TRUE(again.open());
    EXPECT_TRUE(again.has_catalog());
    EXPECT_FALSE(again.refreshing());
    EXPECT_EQ(host::fetch_count(), fetches);
    EXPECT_EQ(again.channel_count(), kChannels);
    EXPECT_EQ(again.group_size(ptv::Group::favorites), 1u);
    EXPECT_EQ(again.group_size(ptv::Group::recent), 1u);
    EXPECT_EQ(again.channel(again.visible(kChannels - 1)).name, "Z-Net 119989");
    again.close();
}

TEST_F(ModelTest, ASourceWithMoreChannelsThanTheAppHoldsKeepsItsFirstOnesAndSaysSo)
{
    const unsigned held = static_cast<unsigned>(iptv::kDefaultMaxChannels);
    std::ofstream(playlist_) << large_list::playlist(held + 20000);
    ptv::Model model(dir_);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle_large(model));
    ASSERT_TRUE(model.has_catalog());
    EXPECT_EQ(model.channel_count(), held);
    EXPECT_EQ(model.health(iptv::SourceKind::Custom), ptv::SourceHealth::ready);
    // The download stopped where the catalog was full.
    EXPECT_LT(host::delivered_bytes(), fs::file_size(playlist_));
    std::vector<ptv::Notice> notices = model.take_notices();
    EXPECT_EQ(std::erase_if(notices, [](const ptv::Notice &notice)
                            { return notice.code == ptv::NoticeCode::saving_channel_list; }),
              1u);
    ASSERT_EQ(notices.size(), 2u);
    EXPECT_EQ(notices[0].body, "250,000 channels");
    EXPECT_EQ(notices[1].level, ptv::Level::warning);
    EXPECT_EQ(notices[1].title, "This source has more channels than ProsperoTV holds");
    EXPECT_EQ(notices[1].body, "Showing the first 250,000 channels.");
    model.close();
}

TEST_F(ModelTest, AnAddressThatIsNoPlaylistIsGivenUpEarly)
{
    // Four megabytes of something else: a web page, a video.
    std::string other;
    while (other.size() < 4u * 1024u * 1024u)
        other += "<p>This is not a channel list, however long it goes on.</p>\n";
    std::ofstream(playlist_) << other;
    ptv::Model model(dir_);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle_large(model));
    EXPECT_FALSE(model.has_catalog());
    EXPECT_TRUE(model.catalog_failed());
    EXPECT_NE(model.catalog_error().find("no channels that can be played"), std::string::npos);
    EXPECT_LT(host::delivered_bytes(), 2u * 1024u * 1024u);
    model.close();
}

// ---- the words ------------------------------------------------------------------

iptv::Channel named(const char *name, const char *url = "https://x.example.invalid/a.m3u8")
{
    iptv::Channel channel;
    channel.name = name;
    channel.url = url;
    return channel;
}

TEST(ChannelText, PlaylistNotesLeaveTheName)
{
    std::vector<std::string> notes;
    EXPECT_EQ(ptv::display_name(named("Alder News (1080p) [Not 24/7]"), &notes), "Alder News");
    ASSERT_EQ(notes.size(), 1u);
    EXPECT_EQ(notes[0], "Not 24/7");

    notes.clear();
    EXPECT_EQ(ptv::display_name(named("Fern 24 (720p) [Geo-blocked] [Not 24/7]"), &notes),
              "Fern 24");
    ASSERT_EQ(notes.size(), 2u);
    EXPECT_EQ(notes[0], "Geo-blocked");
    EXPECT_EQ(notes[1], "Not 24/7");

    EXPECT_EQ(ptv::display_name(named("Harbor (Kids)")), "Harbor (Kids)");
    EXPECT_EQ(ptv::display_name(named("(1080p)")), "(1080p)");
    EXPECT_EQ(ptv::display_name(named("  ")), "Unnamed channel");
    EXPECT_EQ(ptv::display_name(named("Dune One")), "Dune One");
}

TEST(ChannelText, NamesAreFiledUnderTheirLetter)
{
    EXPECT_EQ(ptv::sort_key(named("Alder News (1080p)")), "AALDER NEWS");
    // Accents are put aside, and so is punctuation.
    EXPECT_EQ(ptv::sort_key(named("\xC3\x89lan TV")), "EELAN TV");
    EXPECT_EQ(ptv::sort_key(named("\xC5\x81\xC3\xB3"
                                  "d\xC5\xBA")),
              "LLODZ");
    EXPECT_EQ(ptv::sort_key(named("(( Zed! ))")), "ZZED");
    EXPECT_EQ(ptv::sort_key(named("+Plus TV")), "PPLUS TV");
    // Digits and other scripts go under '#'.
    EXPECT_EQ(ptv::sort_key(named("24 Kitchen")), "#24 KITCHEN");
    const char *cyrillic = "\xD0\x9F\xD0\xB5\xD1\x80\xD0\xB2\xD1\x8B\xD0\xB9";
    EXPECT_EQ(ptv::sort_key(named(cyrillic)), std::string("#") + cyrillic);
    EXPECT_EQ(ptv::letter_of_key("#24"), 0);
    EXPECT_EQ(ptv::letter_of_key("AALDER"), 1);
    EXPECT_EQ(ptv::letter_of_key("ZZED"), 26);
    EXPECT_EQ(ptv::letter_char(0), '#');
    EXPECT_EQ(ptv::letter_char(1), 'A');
    EXPECT_EQ(ptv::letter_char(26), 'Z');
}

TEST_F(ModelTest, TheListsAreInTheOrderOfTheAlphabet)
{
    // The playlist gives them in another order, and writes some with accents.
    std::ofstream(playlist_)
        << "#EXTM3U\n"
           "#EXTINF:-1 tvg-id=\"z.xx\",Zenith\nhttps://s.example.invalid/z\n"
           "#EXTINF:-1 tvg-id=\"e2.xx\",Echo Two\nhttps://s.example.invalid/e2\n"
           "#EXTINF:-1 tvg-id=\"n9.xx\",9 Live\nhttps://s.example.invalid/n9\n"
           "#EXTINF:-1 tvg-id=\"el.xx\",\xC3\x89lan\nhttps://s.example.invalid/el\n"
           "#EXTINF:-1 tvg-id=\"a.xx\",alder\nhttps://s.example.invalid/a\n"
           "#EXTINF:-1 tvg-id=\"e1.xx\",Echo One\nhttps://s.example.invalid/e1\n";
    ptv::Model model(dir_);
    load(model);
    ASSERT_EQ(model.visible_count(), 6u);
    const char *expected[] = {"n9.xx", "a.xx", "e1.xx", "e2.xx", "el.xx", "z.xx"};
    for (unsigned position = 0; position < 6; ++position)
        EXPECT_EQ(model.channel(model.visible(position)).tvg_id, expected[position]) << position;
    EXPECT_EQ(model.letter_at(0), 0);
    EXPECT_EQ(model.letter_at(1), 1);
    EXPECT_EQ(model.letter_at(4), 5);
    EXPECT_EQ(model.letter_start(0), 0);
    EXPECT_EQ(model.letter_start(1), 1);
    EXPECT_EQ(model.letter_start(5), 2);
    EXPECT_EQ(model.letter_start(26), 5);
    EXPECT_EQ(model.letter_start(2), -1); // nothing under B
    // A narrower list keeps the order and has its own letters.
    model.set_query("echo");
    ASSERT_EQ(model.visible_count(), 2u);
    EXPECT_EQ(model.letter_start(5), 0);
    EXPECT_EQ(model.letter_start(1), -1);
    model.close();
}

TEST_F(ModelTest, PlaybackControlsSwitchWithinTheFilteredListAndRecallAllowedHistory)
{
    ptv::Model model(dir_);
    load(model);
    ptv::PlayRequest request;
    const unsigned alder = model.visible(0), bramble = model.visible(1), fern = model.visible(5);
    ASSERT_TRUE(model.play(bramble));
    ASSERT_TRUE(model.take_play_request(&request));
    ASSERT_TRUE(model.play(alder));
    ASSERT_TRUE(model.take_play_request(&request));
    model.set_group(ptv::Group::news);
    ASSERT_EQ(model.visible_count(), 2u);
    model.close(); // Exactly the state the foreground player gets.
    ptv::PlaybackOsd next(model, request), previous(model, request), recent(model, request);
    EXPECT_EQ(next.input(IPTV_INPUT_R1, 1), 2);
    EXPECT_EQ(next.selected_channel(), fern);
    EXPECT_EQ(previous.input(IPTV_INPUT_L1, 1), 2); // wrap at the first channel
    EXPECT_EQ(previous.selected_channel(), fern);
    ptv::PlaybackOsd up(model, request), down(model, request);
    EXPECT_EQ(up.input(IPTV_INPUT_UP, 1), 2);
    EXPECT_EQ(up.selected_channel(), fern);
    EXPECT_EQ(down.input(IPTV_INPUT_DOWN, 1), 2);
    EXPECT_EQ(down.selected_channel(), fern);
    EXPECT_EQ(recent.input(IPTV_INPUT_SQUARE, 1), 2); // previous is outside News
    EXPECT_EQ(recent.selected_channel(), bramble);
    ASSERT_TRUE(model.hide_category("Sports", true));
    ptv::PlaybackOsd hidden(model, request);
    EXPECT_EQ(hidden.input(IPTV_INPUT_SQUARE, 1), 1);
    EXPECT_FALSE(hidden.selected_channel());
    EXPECT_FALSE(model.previous_channel(request.channel_id));
    ASSERT_TRUE(model.hide_category("Sports", false));
    ASSERT_TRUE(model.play(bramble));
    ASSERT_TRUE(model.take_play_request(&request));
    ptv::PlaybackOsd outside(model, request);
    EXPECT_EQ(outside.input(IPTV_INPUT_R1, 1), 2);
    EXPECT_EQ(outside.selected_channel(), alder);
}

TEST_F(ModelTest, PlaybackListBrowsesWithoutTuningAndBackClosesItFirst)
{
    ptv::Model model(dir_);
    load(model);
    ptv::PlayRequest request;
    ASSERT_TRUE(model.play(model.visible(0)));
    ASSERT_TRUE(model.take_play_request(&request));
    ptv::PlaybackOsd controls(model, request);
    EXPECT_EQ(controls.input(IPTV_INPUT_L2, 1), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_RIGHT, 1), 1); // next page, nine rows
    EXPECT_FALSE(controls.selected_channel());
    EXPECT_EQ(controls.input(IPTV_INPUT_CIRCLE, 1), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_CIRCLE, 1), 0); // player handles Back
    EXPECT_EQ(controls.input(IPTV_INPUT_L2, 1), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 1), 2);
    EXPECT_EQ(controls.selected_channel(), model.visible(9));
    request.record_channel_result = false; // VOD/catch-up must not zap to live.
    ptv::PlaybackOsd vod(model, request);
    EXPECT_EQ(vod.input(IPTV_INPUT_R1, 1), 0);
    EXPECT_EQ(vod.input(IPTV_INPUT_SQUARE, 1), 0);
    EXPECT_EQ(vod.input(IPTV_INPUT_CROSS, 1), 0);
    EXPECT_FALSE(vod.selected_channel());
    model.close();
}

TEST_F(ModelTest, LiveReplayKeepsPausedBannerAndPreservesMenuNavigation)
{
    ptv::Model model(dir_);
    load(model);
    ptv::PlayRequest request;
    ASSERT_TRUE(model.play(model.visible(0)));
    ASSERT_TRUE(model.take_play_request(&request));
    ptv::PlaybackOsd controls(model, request);
    ASSERT_NE(std::getenv("KIT_FONTS"), nullptr);
    ASSERT_TRUE(controls.load_fonts(std::getenv("KIT_FONTS")));
    iptv_player_live_state_t state{1000000, 61000000, 31000000, 1, 0, 0};
    controls.set_live_state(state);
    std::vector<std::uint8_t> surface(1920 * 1088 * 3 / 2, 100);
    const auto draw = [&](std::uint64_t now)
    { return controls.draw(surface.data(), surface.size(), 1920, 1088, 1920, 1080, 8, now); };
    EXPECT_TRUE(draw(1));
    EXPECT_FALSE(draw(6000001));
    state.paused = 1;
    controls.set_live_state(state);
    EXPECT_TRUE(draw(12000001)); // A paused picture must keep its playback controls visible.
    state.expired = 1;
    controls.set_live_state(state);
    EXPECT_TRUE(draw(18000001));
    // Player owns replay outside menus; Cross is its pause there.
    for (const auto key : {IPTV_INPUT_PLAY_PAUSE, IPTV_INPUT_CROSS, IPTV_INPUT_GO_LIVE,
                           IPTV_INPUT_LEFT, IPTV_INPUT_RIGHT})
        EXPECT_EQ(controls.input(key, 18000001), 0);
    EXPECT_FALSE(controls.selected_channel());
    EXPECT_EQ(controls.input(IPTV_INPUT_L2, 18000002), 1);    // The channel list.
    EXPECT_EQ(controls.input(IPTV_INPUT_RIGHT, 18000003), 1); // Page the channel list.
    EXPECT_EQ(controls.input(IPTV_INPUT_PLAY_PAUSE, 18000003), 0); // Play still pauses.
    EXPECT_EQ(controls.input(IPTV_INPUT_L2, 18000004), 1);         // L2 closes it again.
    EXPECT_EQ(controls.input(IPTV_INPUT_L2, 18000004), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_CIRCLE, 18000004), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_OPTIONS, 18000005), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_LEFT, 18000006), 1); // Browse tracks, never seek.
    EXPECT_EQ(controls.input(IPTV_INPUT_CIRCLE, 18000007), 1);
    state.paused = 0;
    controls.set_live_state(state);
    EXPECT_FALSE(draw(30000001));
    for (const auto key : {IPTV_INPUT_PLAY_PAUSE, IPTV_INPUT_GO_LIVE, IPTV_INPUT_L2})
    {
        const auto menu = ptv::remote_input(key);
        EXPECT_EQ(menu.pressed, 0u);
        EXPECT_EQ(menu.held, 0u);
        EXPECT_EQ(menu.nav, hui::Direction::none);
    }
    model.close();
}

TEST_F(ModelTest, PlaybackChannelListIsTheThemedSheetAtTheScreensResolution)
{
    ptv::Model model(dir_);
    load(model);
    ptv::PlayRequest request;
    ASSERT_TRUE(model.play(model.visible(0)));
    ASSERT_TRUE(model.take_play_request(&request));
    ptv::PlaybackOsd controls(model, request);
    ASSERT_NE(std::getenv("KIT_FONTS"), nullptr);
    ASSERT_TRUE(controls.load_fonts(std::getenv("KIT_FONTS")));
    const std::size_t plane = 1920 * 1088 * 3 / 2;
    std::vector<std::uint8_t> color(plane, 16), mask(plane, 16);
    std::fill(color.begin() + 1920 * 1088, color.end(), 128);
    std::fill(mask.begin() + 1920 * 1088, mask.end(), 128);
    const auto screen = [&] {
        return controls.draw_screen(color.data(), mask.data(), plane, 1920, 1088, 1920, 1080, 8, 0);
    };
    (void)screen();
    EXPECT_EQ(controls.input(IPTV_INPUT_L2, 1), 1); // the list
    EXPECT_FALSE(controls.draw(nullptr, 0, 720, 576, 720, 576, 8, 2));
    EXPECT_EQ(screen(), 3);
    EXPECT_GT(mask[400 * 1920 + 1500], 200); // the sheet at the right
    EXPECT_EQ(mask[400 * 1920 + 300], 16);
    EXPECT_EQ(controls.input(IPTV_INPUT_CIRCLE, 3), 1);
    EXPECT_FALSE(controls.draw(nullptr, 0, 720, 576, 720, 576, 8, 60000000));
    controls.input(-1, 60000000);
    EXPECT_EQ(screen(), 2);
    EXPECT_EQ(mask[400 * 1920 + 1500], 16);
    model.close();
}

TEST_F(ModelTest, PlaybackAudioMenuSelectsLanguagesAndOffWithoutZapping)
{
    ptv::Model model(dir_);
    load(model);
    ptv::PlayRequest request;
    ASSERT_TRUE(model.play(model.visible(0)));
    ASSERT_TRUE(model.take_play_request(&request));
    ptv::PlaybackOsd controls(model, request);
    iptv_player_audio_state_t state{};
    state.count = 2;
    state.tracks[0] = {0x111, 0x0f, "eng", 0};
    state.tracks[1] = {0x112, 0x0f, "spa", 0};
    state.selected_pid = 0x111;
    controls.set_audio_state(state);
    // The menu opens on Audio; Cross lists the tracks at the one playing.
    EXPECT_EQ(controls.input(IPTV_INPUT_OPTIONS, 1), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 2), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_DOWN, 2), 1);
    EXPECT_FALSE(controls.selected_channel());
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 3), 1);
    EXPECT_EQ(controls.take_audio_selection(), 0x112u);
    EXPECT_FALSE(controls.take_audio_selection());
    state.pending = 1;
    controls.set_audio_state(state);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 4), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 4), 1);
    EXPECT_FALSE(controls.take_audio_selection());
    state.pending = 0;
    state.selected_pid = 0x112;
    controls.set_audio_state(state);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 5), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_UP, 5), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_UP, 5), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 6), 1);
    EXPECT_EQ(controls.take_audio_selection(), 0u);
    EXPECT_EQ(controls.input(IPTV_INPUT_CIRCLE, 7), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_CIRCLE, 8), 0);
    request.record_channel_result = false;
    ptv::PlaybackOsd vod(model, request);
    vod.set_audio_state(state);
    EXPECT_EQ(vod.input(IPTV_INPUT_OPTIONS, 9), 1);
    EXPECT_EQ(vod.input(IPTV_INPUT_CROSS, 10), 1);
    EXPECT_EQ(vod.input(IPTV_INPUT_CROSS, 10), 1);
    EXPECT_EQ(vod.take_audio_selection(), 0x112u);
    EXPECT_FALSE(vod.selected_channel());
    model.close();
}

TEST_F(ModelTest, PlaybackAudioMenuHandlesChangingTracksAndLastPage)
{
    ptv::Model model(dir_);
    load(model);
    ptv::PlayRequest request;
    ASSERT_TRUE(model.play(model.visible(0)));
    ASSERT_TRUE(model.take_play_request(&request));
    ptv::PlaybackOsd controls(model, request);
    ASSERT_NE(std::getenv("KIT_FONTS"), nullptr);
    ASSERT_TRUE(controls.load_fonts(std::getenv("KIT_FONTS")));
    iptv_player_audio_state_t state{};
    state.count = IPTV_STREAM_MAX_AUDIO_TRACKS;
    for (unsigned i = 0; i < state.count; ++i)
        state.tracks[i] = {0x111 + i, 0x0f, "eng", 0};
    controls.set_audio_state(state);
    EXPECT_EQ(controls.input(IPTV_INPUT_OPTIONS, 1), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 2), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_UP, 2), 1); // Off wraps round to the last track.
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 3), 1);
    EXPECT_EQ(controls.take_audio_selection(), 0x111u + 31);
    std::vector<std::uint8_t> surface(1920 * 1088 * 3 / 2, 16);
    ASSERT_TRUE(controls.draw(surface.data(), surface.size(), 1920, 1088, 1920, 1080, 8, 10000000));
    // A provider can remove tracks while its menu is open.
    state.count = 1;
    state.result = IPTV_STREAM_NATIVE_ERROR;
    controls.set_audio_state(state);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 4), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_DOWN, 4), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 4), 1);
    EXPECT_EQ(controls.take_audio_selection(), 0x111u);
    ASSERT_TRUE(controls.draw(surface.data(), surface.size(), 1920, 1088, 1920, 1080, 8, 30000000));
    state.count = 0;
    controls.set_audio_state(state);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 5), 1);
    EXPECT_FALSE(controls.take_audio_selection());
    model.close();
}

TEST_F(ModelTest, SubtitleSelectionUsesItsOwnSettingAndCaptionsOutliveTheBanner)
{
    ptv::Model model(dir_);
    load(model);
    ptv::PlayRequest request;
    ASSERT_TRUE(model.play(model.visible(0)));
    ASSERT_TRUE(model.take_play_request(&request));
    ptv::PlaybackOsd controls(model, request);
    iptv::SubtitleState state;
    state.tracks = {{11, iptv::SubtitleCodec::subrip, "eng", "English", false, false},
                    {12, iptv::SubtitleCodec::subrip, "spa", "Español", false, false}};
    controls.set_subtitle_state(state);
    // No audio tracks: the menu opens on the sound delay, and Subtitles is next.
    EXPECT_EQ(controls.input(IPTV_INPUT_OPTIONS, 1), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_DOWN, 2), 1);
    EXPECT_FALSE(controls.selected_channel());
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 3), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_DOWN, 3), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 4), 1);
    EXPECT_EQ(controls.take_subtitle_selection(), 11u);
    EXPECT_FALSE(controls.take_audio_selection());
    EXPECT_FALSE(controls.take_subtitle_selection());
    state.selected = 11;
    controls.set_subtitle_state(state);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 5), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_UP, 5), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 6), 1);
    EXPECT_EQ(controls.take_subtitle_selection(), 0u);
    EXPECT_EQ(controls.input(IPTV_INPUT_CIRCLE, 7), 1);
    ASSERT_NE(std::getenv("KIT_FONTS"), nullptr);
    ASSERT_TRUE(controls.load_fonts(std::getenv("KIT_FONTS")));
    EXPECT_TRUE(controls.draw(nullptr, 0, 1920, 1088, 1920, 1080, 8, 1));
    auto cue = std::make_shared<iptv::SubtitleCue>();
    cue->text = "Hello, world!\n字幕测试";
    std::vector<std::shared_ptr<const iptv::SubtitleCue>> cues{cue};
    std::vector<std::uint8_t> video(1920 * 1088 * 3 / 2, 77);
    EXPECT_TRUE(
        controls.draw(video.data(), video.size(), 1920, 1088, 1920, 1080, 8, 10000000, cues));
    EXPECT_GT(std::count(video.begin(), video.begin() + 1920 * 1080, 235), 100);
    EXPECT_FALSE(controls.draw(nullptr, 0, 1920, 1088, 1920, 1080, 8, 11000000));
    EXPECT_EQ(controls.input(IPTV_INPUT_OPTIONS, 12000000), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_DOWN, 12000001), 1);
    state.tracks.clear();
    controls.set_subtitle_state(state);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 12000002), 1);
    EXPECT_FALSE(controls.take_subtitle_selection());
    model.close();
}

TEST_F(ModelTest, PlaybackBannerExpiresFromFirstPictureAndCanBeRequestedAgain)
{
    ptv::Model model(dir_);
    load(model);
    ptv::PlayRequest request;
    ASSERT_TRUE(model.play(model.visible(0)));
    ASSERT_TRUE(model.take_play_request(&request));
    ptv::PlaybackOsd controls(model, request);
    ASSERT_NE(std::getenv("KIT_FONTS"), nullptr);
    ASSERT_TRUE(controls.load_fonts(std::getenv("KIT_FONTS")));
    EXPECT_TRUE(controls.draw(nullptr, 0, 1920, 1088, 1920, 1080, 8, 10000000));
    EXPECT_TRUE(controls.draw(nullptr, 0, 1920, 1088, 1920, 1080, 8, 14999999));
    EXPECT_FALSE(controls.draw(nullptr, 0, 1920, 1088, 1920, 1080, 8, 15000000));
    EXPECT_EQ(controls.input(IPTV_INPUT_TRIANGLE, 20000000), 1);
    EXPECT_TRUE(controls.draw(nullptr, 0, 1920, 1088, 1920, 1080, 8, 24999999));
    EXPECT_FALSE(controls.draw(nullptr, 0, 1920, 1088, 1920, 1080, 8, 25000000));
    EXPECT_EQ(controls.input(IPTV_INPUT_L2, 26000000), 1);
    EXPECT_TRUE(controls.draw(nullptr, 0, 1920, 1088, 1920, 1080, 8, 99000000));
    model.close();
}

TEST(ChannelText, SizesAndCodecsAreReadFromTheRecord)
{
    EXPECT_EQ(ptv::quality_of(named("Ember Max (2160p)")), ptv::kQualityUhd);
    EXPECT_EQ(ptv::quality_of(named("Alder News (1080p)")), ptv::kQualityFullHd);
    EXPECT_EQ(ptv::quality_of(named("Bramble HD")), ptv::kQualityHd);
    EXPECT_EQ(ptv::quality_of(named("Clover (576p)")), ptv::kQualitySd);
    EXPECT_EQ(ptv::quality_of(named("Dune One")), ptv::kQualityAny);
    EXPECT_EQ(ptv::resolution_label(named("Clover (576p)")), "576p");
    EXPECT_EQ(ptv::resolution_label(named("Ember Max (2160p)")), "4K");
    EXPECT_EQ(ptv::resolution_label(named("Dune One")), "");
    EXPECT_STREQ(ptv::codec_label(named("Dune", "https://x.example.invalid/hevc/a.m3u8")), "HEVC");
    EXPECT_STREQ(ptv::codec_label(named("Dune")), "");
}

TEST(ChannelText, MonogramsPlacesAndNumbers)
{
    EXPECT_EQ(ptv::monogram(named("Alder News")), "AN");
    EXPECT_EQ(ptv::monogram(named("Kestrel")), "KE");
    EXPECT_EQ(ptv::monogram(named("\xE4\xB8\xAD\xE6\x96\x87")), "\xE4\xB8\xAD");
    iptv::Channel channel = named("Alder");
    EXPECT_EQ(ptv::place_line(channel), "World");
    EXPECT_EQ(ptv::category_of(channel), "Uncategorized");
    channel.tvg_country = "US;CA";
    channel.tvg_language = "English";
    channel.group_title = "News;Business";
    EXPECT_EQ(ptv::place_line(channel), "US  \xC2\xB7  English");
    EXPECT_EQ(ptv::category_of(channel), "News");
}

// The suite fails a test whose UI thread waits (ui_thread_check.hpp).
static_assert(std::is_base_of_v<UiThreadChecked, ModelTest>);
} // namespace

TEST(ChannelText, DecorativeLettersReadAsPlainOnes)
{
    EXPECT_EQ(ptv::plain_text("4K| \xE1\xB5\x81\xE1\xB4\xB4\xE1\xB4\xB0 "
                              "\xC2\xB3\xE2\x81\xB8\xE2\x81\xB4\xE2\x81\xB0\xE1\xB4\xBE"),
              "4K| UHD 3840P");
    // Raised small letters are a provider's capitals: "RAW 60FPS".
    EXPECT_EQ(ptv::plain_text("\xE1\xB4\xBF\xE1\xB4\xAC\xE1\xB5\x82 "
                              "\xE2\x81\xB6\xE2\x81\xB0\xE1\xB6\xA0\xE1\xB5\x96\xCB\xA2"),
              "RAW 60FPS");
    // Full-width forms, and everything else as it came (accents, other scripts, broken bytes).
    EXPECT_EQ(ptv::plain_text("\xEF\xBC\xA8\xEF\xBC\xA4"), "HD");
    EXPECT_EQ(ptv::plain_text("Caf\xC3\xA9 \xE4\xB8\xAD\xE6\x96\x87 \xD0\xA2\xD0\x92"),
              "Caf\xC3\xA9 \xE4\xB8\xAD\xE6\x96\x87 \xD0\xA2\xD0\x92");
    EXPECT_EQ(ptv::plain_text("ok \xE1\xB5"), "ok \xE1\xB5");
    EXPECT_EQ(ptv::plain_text(""), "");
}

TEST(ChannelText, LabelsLeaveSignsOut)
{
    EXPECT_EQ(ptv::label_text("RX| RELAX 4K \xE2\x98\xBC"), "RX| RELAX 4K");
    EXPECT_EQ(ptv::label_text("\xE2\x98\x85 VIP \xE2\x98\x85  SPORTS \xF0\x9F\x8F\x86"),
              "VIP SPORTS");
    // A label that is only signs is kept rather than emptied.
    EXPECT_EQ(ptv::label_text("\xE2\x98\x85\xE2\x98\x85"), "\xE2\x98\x85\xE2\x98\x85");
    EXPECT_EQ(ptv::label_text("US| NETFLIX \xE1\xB4\xBF\xE1\xB4\xAC\xE1\xB5\x82"),
              "US| NETFLIX RAW");
}

TEST(CategoryPath, ASlashInsideAWordIsPartOfTheName)
{
    EXPECT_EQ(ptv::category_parent("US / Sports / Football"), "US / Sports");
    EXPECT_EQ(ptv::category_leaf("US / Sports / Football"), "Football");
    EXPECT_EQ(ptv::category_parent("US| 24/7 SHOWS"), "US");
    EXPECT_EQ(ptv::category_leaf("US| 24/7 SHOWS"), "24/7 SHOWS");
    EXPECT_EQ(ptv::category_leaf("US| ENTERTAINMENT HD/RAW 60FPS"), "ENTERTAINMENT HD/RAW 60FPS");
    EXPECT_EQ(ptv::category_parent("B/R MAX SPORTS"), "");
    EXPECT_EQ(ptv::category_leaf("B/R MAX SPORTS"), "B/R MAX SPORTS");
    EXPECT_EQ(ptv::category_parent("US/ Sports"), "US");
    EXPECT_EQ(ptv::category_parent("US::Sports::Football"), "US::Sports");
    EXPECT_EQ(ptv::category_leaf("US::Sports::Football"), "Football");
    EXPECT_TRUE(ptv::category_belongs("US| 24/7 SHOWS", "US"));
    EXPECT_FALSE(ptv::category_belongs("US| 24/7 SHOWS", "US| 24"));
}

TEST_F(ModelTest, PlaybackPictureModesDoNotSelectTracksOrChannels)
{
    ptv::Model model(dir_);
    load(model);
    ptv::PlayRequest request;
    ASSERT_TRUE(model.play(model.visible(0)));
    ASSERT_TRUE(model.take_play_request(&request));
    ptv::PlaybackOsd controls(model, request);
    // Sound delay, subtitle size and colour, then Picture: Up wraps round to it.
    EXPECT_EQ(controls.input(IPTV_INPUT_OPTIONS, 1), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_UP, 2), 1);
    for (unsigned mode = 0; mode < 7; ++mode)
    {
        // The list opens at the mode in use; the next one is below it.
        EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 3), 1);
        if (mode)
            EXPECT_EQ(controls.input(IPTV_INPUT_DOWN, 3), 1);
        EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 3), 1);
        EXPECT_EQ(controls.take_picture_selection(), mode);
        EXPECT_FALSE(controls.take_picture_selection());
        EXPECT_FALSE(controls.take_audio_selection());
        EXPECT_FALSE(controls.take_subtitle_selection());
        EXPECT_FALSE(controls.selected_channel());
    }
    EXPECT_EQ(controls.input(IPTV_INPUT_UP, 4), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_UP, 4), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 5), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_DOWN, 5), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 5), 1);
    EXPECT_FALSE(controls.take_picture_selection());
    ptv::Settings picture;
    ASSERT_TRUE(controls.copy_picture_settings(picture));
    EXPECT_EQ(picture.picture_mode, 6);
    EXPECT_EQ(picture.subtitle_size, 2);
    controls.input(IPTV_INPUT_DOWN, 5);
    controls.input(IPTV_INPUT_RIGHT, 5);
    controls.input(IPTV_INPUT_DOWN, 5);
    controls.input(IPTV_INPUT_CROSS, 5);
    ASSERT_TRUE(controls.copy_picture_settings(picture));
    EXPECT_EQ(picture.subtitle_color, 1);
    ASSERT_TRUE(ptv::save_settings(dir_, picture));
    EXPECT_EQ(ptv::load_settings(dir_), picture);
    EXPECT_EQ(controls.input(IPTV_INPUT_CIRCLE, 6), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_CIRCLE, 7), 0);
    model.close();
}

TEST_F(ModelTest, ChannelHistoryPersistsFirstObservationAndSourceScopedWatchCounts)
{
    const ptv::jobs::AllowBlocking test("test"); // the library itself, read here on purpose
    const auto first = iptv::ParseExtendedM3u("#EXTM3U\n#EXTINF:-1,Alpha\nhttps://host/a.ts\n", 1);
    const auto expanded = iptv::ParseExtendedM3u(
        "#EXTM3U\n#EXTINF:-1,Alpha\nhttps://host/a.ts\n#EXTINF:-1,Beta\nhttps://host/b.ts\n", 1);
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir_ + "/history.sqlite3"));
        ASSERT_TRUE(library.observe_channels(1, first, 100));
        ASSERT_TRUE(library.observe_channels(1, expanded, 200));
        ASSERT_TRUE(library.record_watch(1, expanded[1].id));
        ASSERT_TRUE(library.record_watch(1, expanded[1].id));
        EXPECT_FALSE(library.record_watch(2, expanded[1].id));
    }
    ptv::Library library;
    ASSERT_TRUE(library.open(dir_ + "/history.sqlite3"));
    ASSERT_TRUE(library.observe_channels(1, expanded, 300));
    const auto stats = library.channel_history(1, expanded);
    ASSERT_EQ(stats.size(), 2u);
    EXPECT_EQ(stats[0].first_seen, 100);
    EXPECT_EQ(stats[1].first_seen, 200);
    EXPECT_EQ(stats[0].watches, 0);
    EXPECT_EQ(stats[1].watches, 2);
    EXPECT_EQ(library.channel_history(2, expanded)[1].watches, 0);
    ptv::SavedSource source;
    source.id = 5;
    source.kind = 1;
    source.name = "Temporary playlist";
    source.url = "https://host/list.m3u";
    ASSERT_TRUE(library.save_source(&source));
    ASSERT_TRUE(library.observe_channels(5, expanded, 400));
    ASSERT_TRUE(library.record_watch(5, expanded[1].id));
    ASSERT_TRUE(library.remove_source(5));
    EXPECT_EQ(library.channel_history(5, expanded)[1].first_seen, 0);
}
TEST_F(ModelTest, HistoryListsRankPersistAndRespectFilters)
{
    std::string alpha, beta;
    {
        ptv::Model model(dir_);
        load(model);
        alpha = model.channel(0).id;
        beta = model.channel(1).id;
        model.report_watch(beta);
        model.report_watch(beta);
        model.report_watch(alpha);
        model.set_group(ptv::Group::most_watched);
        ASSERT_EQ(model.visible_count(), 2u);
        EXPECT_EQ(model.channel(model.visible(0)).id, beta);
        EXPECT_EQ(model.position_of(alpha), 1);
        model.set_query("Alder");
        ASSERT_EQ(model.visible_count(), 1u);
        EXPECT_EQ(model.channel(model.visible(0)).id, alpha);
        model.close();
    }
    ptv::Model reopened(dir_);
    load(reopened);
    reopened.set_group(ptv::Group::most_watched);
    ASSERT_EQ(reopened.visible_count(), 2u);
    EXPECT_EQ(reopened.channel(reopened.visible(0)).id, beta);
    reopened.set_group(ptv::Group::recently_added);
    EXPECT_EQ(reopened.visible_count(), 12u);
    EXPECT_EQ(reopened.group_size(ptv::Group::most_watched), 2u);
}

TEST(ChannelHistory, CountsOnlySessionsThatActuallyPresentedVideo)
{
    EXPECT_TRUE(ptv::completed_watch("presented_frames=300\n", 10, 1));
    EXPECT_FALSE(ptv::completed_watch("presented_frames=300\n", 9, 1));
    EXPECT_FALSE(ptv::completed_watch("presented_frames=300\n", 20, -1));
    EXPECT_FALSE(ptv::completed_watch("presented_frames=0\n", 20, 1));
    EXPECT_FALSE(ptv::completed_watch("presented_frames=123garbage\n", 20, 1));
    EXPECT_FALSE(ptv::completed_watch("", 20, 1));
}

TEST_F(ModelTest, PhoneSourceHttpDefaultsApplyToPlaylistAndChannelOverridesWin)
{
    std::ofstream(playlist_)
        << "#EXTM3U\n#EXTINF:-1,A\nhttps://stream.invalid/a.ts\n"
           "#EXTINF:-1,B\n#EXTVLCOPT:http-user-agent=ChannelPlayer/3\n"
           "#EXTVLCOPT:http-referrer=https://channel.invalid/watch\nhttps://stream.invalid/b.ts\n";
    ptv::Model model(dir_);
    load(model);
    std::string output;
    EXPECT_EQ(
        model.remote_sources(
            R"({"operation":"save","id":2,"kind":1,"name":"Headers","url":"https://source.invalid/list.m3u","username":"","mac":"","schedule":2,"userAgent":"SourcePlayer/1","referrer":"https://source.invalid/watch"})",
            output),
        200)
        << output;
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.play(0));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.user_agent, "SourcePlayer/1");
    EXPECT_EQ(request.referrer, "https://source.invalid/watch");
    ASSERT_TRUE(model.play(1));
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.user_agent, "ChannelPlayer/3");
    EXPECT_EQ(request.referrer, "https://channel.invalid/watch");
    bool fetched_source = false;
    for (const auto &fetched : host::requests())
        if (fetched.url == "https://source.invalid/list.m3u")
        {
            fetched_source = true;
            EXPECT_EQ(fetched.user_agent, "SourcePlayer/1");
            EXPECT_EQ(fetched.referrer, "https://source.invalid/watch");
        }
    EXPECT_TRUE(fetched_source);
    ASSERT_EQ(model.remote_sources("", output), 200);
    EXPECT_NE(output.find("SourcePlayer/1"), std::string::npos);
    EXPECT_NE(output.find("https://source.invalid/watch"), std::string::npos);
    model.close();
}

TEST_F(ModelTest, SourceHttpControllerFormSavesBothFieldsTogether)
{
    ptv::Model model(dir_);
    ptv::TextInput keys(model);
    load(model);
    model.edit_source_http(2);
    test::typing_frame(keys, model);
    EXPECT_EQ(host::keyboard_title(), "Source user agent (1 of 3)");
    host::set_keyboard_text("RemotePlayer/2");
    test::typing_frame(keys, model);
    EXPECT_EQ(host::keyboard_title(), "Source referrer (2 of 3)");
    host::set_keyboard_text("https://provider.invalid/watch");
    test::typing_frame(keys, model);
    EXPECT_EQ(host::keyboard_title(), "Custom HTTP header");
    host::set_keyboard_text("X-Key: secret");
    test::typing_frame(keys, model);
    host::set_keyboard_text("x-key: replacement");
    test::typing_frame(keys, model);
    host::set_keyboard_text("Host: bad");
    test::typing_frame(keys, model);
    host::set_keyboard_text("X-Bad: one\r\nInjected: value");
    test::typing_frame(keys, model);
    host::set_keyboard_text("");
    test::typing_frame(keys, model);
    EXPECT_EQ(model.saved_source(2)->extra_headers, "x-key: replacement");
    EXPECT_EQ(model.saved_source(2)->user_agent, "RemotePlayer/2");
    EXPECT_EQ(model.saved_source(2)->referrer, "https://provider.invalid/watch");
    model.close();
}

TEST_F(ModelTest, UserAgentPresetsPersistClearAndRejectInjectionWithoutSelectingInactiveSource)
{
    ptv::Model model(dir_);
    load(model);
    const auto selected = model.selected_source_id();
    const auto before = *model.saved_source(2);
    EXPECT_FALSE(model.set_source_user_agent(1, "IPTVSmartersPro"));
    ASSERT_TRUE(model.set_source_user_agent(2, "IPTVSmartersPro"));
    EXPECT_EQ(model.selected_source_id(), selected);
    const auto &after = *model.saved_source(2);
    EXPECT_EQ(after.id, before.id);
    EXPECT_EQ(after.kind, before.kind);
    EXPECT_EQ(after.name, before.name);
    EXPECT_EQ(after.url, before.url);
    EXPECT_EQ(after.username, before.username);
    EXPECT_EQ(after.password, before.password);
    EXPECT_EQ(after.mac, before.mac);
    EXPECT_EQ(after.schedule, before.schedule);
    EXPECT_EQ(after.referrer, before.referrer);
    EXPECT_EQ(after.extra_headers, before.extra_headers);
    EXPECT_EQ(host::keyboard_requests(), 0);
    EXPECT_FALSE(model.set_source_user_agent(2, "bad\r\nAuthorization: injected"));
    EXPECT_FALSE(model.set_source_user_agent(2, std::string(513, 'x')));
    EXPECT_EQ(model.saved_source(2)->user_agent, "IPTVSmartersPro");
    model.close();
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(model.saved_source(2)->user_agent, "IPTVSmartersPro");
    ASSERT_TRUE(model.set_source_user_agent(2, "VLC/3.0.21 LibVLC/3.0.21"));
    EXPECT_EQ(model.saved_source(2)->user_agent, "VLC/3.0.21 LibVLC/3.0.21");
    ASSERT_TRUE(model.set_source_user_agent(2, ""));
    EXPECT_TRUE(model.saved_source(2)->user_agent.empty());
    model.close();
}

TEST_F(ModelTest, UserAgentPresetReachesDownloadsAndPlaybackWithoutReplacingOtherHeaders)
{
    std::ofstream(playlist_) << "#EXTM3U\n#EXTINF:-1,A\nhttps://stream.invalid/a.ts\n"
                                "#EXTINF:-1,B\n#EXTVLCOPT:http-user-agent=ChannelPlayer/3\nhttps://"
                                "stream.invalid/b.ts\n";
    ptv::Model model(dir_);
    load(model);
    std::string response;
    ASSERT_EQ(
        model.remote_sources(
            R"({"operation":"save","id":2,"kind":1,"name":"Headers","url":"https://source.invalid/list.m3u","schedule":2,"userAgent":"Original","referrer":"https://source.invalid/watch","extraHeaders":"X-Key: retained"})",
            response),
        200);
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.set_source_user_agent(2, "IPTVSmartersPro"));
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(model.saved_source(2)->referrer, "https://source.invalid/watch");
    EXPECT_EQ(model.saved_source(2)->extra_headers, "X-Key: retained");
    model.refresh();
    ASSERT_TRUE(settle(model));
    bool fetched = false;
    for (const auto &request : host::requests())
        if (request.url == "https://source.invalid/list.m3u" &&
            request.user_agent == "IPTVSmartersPro")
        {
            fetched = true;
            EXPECT_EQ(request.referrer, "https://source.invalid/watch");
        }
    EXPECT_TRUE(fetched);
    ptv::PlayRequest request;
    ASSERT_TRUE(model.play(0));
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.user_agent, "IPTVSmartersPro");
    EXPECT_EQ(request.extra_headers, "X-Key: retained");
    ASSERT_TRUE(model.play(1));
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.user_agent, "ChannelPlayer/3");
    ASSERT_TRUE(model.set_source_user_agent(2, ""));
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.play(0));
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_TRUE(request.user_agent.empty());
    EXPECT_EQ(request.referrer, "https://source.invalid/watch");
    EXPECT_EQ(request.extra_headers, "X-Key: retained");
    model.close();
}

TEST_F(ModelTest, PhoneCustomHeadersPreserveSecretsAndRejectEscapedInjection)
{
    ptv::Model model(dir_);
    load(model);
    std::string output;
    const std::string prefix =
        R"({"operation":"save","id":2,"kind":1,"name":"Custom","url":"https://source.invalid/list.m3u","schedule":2)";
    host::set_network_response("https://source.invalid/list.m3u", playlist_);
    for (const auto *bad :
         {R"(X-Key: a\r\nBad: b)", R"(X-Key: a\u0000b)", R"(X-Key: a\nBad)", "Host: bad"})
    {
        EXPECT_EQ(model.remote_sources(prefix + ",\"extraHeaders\":\"" + bad + "\"}", output), 400);
        EXPECT_TRUE(model.saved_source(2)->extra_headers.empty());
    }
    ASSERT_EQ(
        model.remote_sources(prefix + R"(,"extraHeaders":"X-Key: secret\nX-Device: tv"})", output),
        200);
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(model.saved_source(2)->extra_headers, "X-Key: secret\nX-Device: tv");
    ASSERT_EQ(model.remote_sources("", output), 200);
    EXPECT_EQ(output.find("secret"), std::string::npos);
    EXPECT_NE(output.find("\"extraHeadersSet\":true"), std::string::npos);
    ASSERT_TRUE(model.play(0));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    EXPECT_EQ(request.extra_headers, "X-Key: secret\nX-Device: tv");
    EXPECT_EQ(request.credential_origin, "https://source.invalid/list.m3u");
    const auto preview = model.preview_request(request.channel_id);
    ASSERT_TRUE(preview);
    EXPECT_EQ(preview->extra_headers, request.extra_headers);
    EXPECT_EQ(preview->credential_origin, request.credential_origin);
    EXPECT_EQ(model.remote_sources(prefix + "}", output), 200);
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(model.saved_source(2)->extra_headers, request.extra_headers);
    EXPECT_EQ(model.remote_sources(prefix + R"(,"extraHeaders":""})", output), 200);
    ASSERT_TRUE(settle(model));
    EXPECT_TRUE(model.saved_source(2)->extra_headers.empty());
    model.close();
}

TEST_F(ModelTest, QualityPickerReopensOnlyPlayableChoicesAndKeepsTracksAcrossIds)
{
    ptv::Model model(dir_);
    load(model);
    ptv::PlayRequest request;
    request.live = false;
    ptv::PlaybackOsd controls(model, request);
    // Without a choice of qualities there is no Quality row: Up wraps round to Picture.
    EXPECT_EQ(controls.input(IPTV_INPUT_OPTIONS, 1), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_UP, 2), 1);
    EXPECT_FALSE(controls.quality_selection());
    iptv_player_quality_state_t quality{};
    quality.count = 1;
    controls.set_quality_state(quality);
    EXPECT_EQ(controls.input(IPTV_INPUT_DOWN, 3), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_UP, 3), 1);
    EXPECT_FALSE(controls.quality_selection());
    quality.count = 2;
    quality.variants[0] = {2000000, 1280, 720, IPTV_HLS_CODEC_AVC, IPTV_HLS_VIDEO_RANGE_SDR};
    controls.set_quality_state(quality);
    ASSERT_NE(std::getenv("KIT_FONTS"), nullptr);
    ASSERT_TRUE(controls.load_fonts(std::getenv("KIT_FONTS")));
    std::vector<std::uint8_t> video(1920 * 1088 * 3 / 2, 77);
    EXPECT_TRUE(controls.draw(video.data(), video.size(), 1920, 1088, 1920, 1080, 8, 3));
    EXPECT_EQ(controls.input(IPTV_INPUT_DOWN, 4), 1);  // Quality, after Picture.
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 4), 1); // Opens at the quality playing.
    EXPECT_EQ(controls.input(IPTV_INPUT_DOWN, 5), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 6), 1); // Unsupported row cannot reopen.
    EXPECT_FALSE(controls.quality_selection());
    EXPECT_EQ(controls.input(IPTV_INPUT_UP, 7), 1);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 8), 2);
    ASSERT_TRUE(controls.quality_selection());
    EXPECT_EQ(controls.quality_selection()->bandwidth, 2000000u);
    ptv::PlaybackResume resume;
    resume.audio.count = 1;
    resume.audio.tracks[0] = {101, 15, "eng", 0};
    resume.audio.selected_pid = 101;
    resume.audio.delay_ms = 250;
    resume.subtitles.tracks = {{1, iptv::SubtitleCodec::webvtt, "en", "English", false, false}};
    resume.subtitles.selected = 1;
    resume.media.paused = 1;
    controls.restore_playback(resume);
    EXPECT_EQ(controls.take_audio_delay(), 250);
    auto audio = resume.audio;
    audio.tracks[0].pid = 202;
    audio.selected_pid = 202;
    controls.set_audio_state(audio);
    EXPECT_EQ(controls.take_audio_selection(), 202u);
    auto subtitles = resume.subtitles;
    subtitles.tracks[0].id = 9;
    controls.set_subtitle_state(subtitles);
    EXPECT_EQ(controls.take_subtitle_selection(), 9u);
    iptv_player_media_state_t media{};
    controls.set_media_state(media);
    EXPECT_FALSE(controls.take_media_pause());
    media.available = 1;
    controls.set_media_state(media);
    EXPECT_EQ(controls.take_media_pause(), true);
    controls.set_media_state(media);
    EXPECT_FALSE(controls.take_media_pause());
    controls.restore_playback(resume);
    audio.tracks[0] = {303, 15, "spa", 0};
    controls.set_audio_state(audio);
    EXPECT_FALSE(controls.take_audio_selection());
    resume.audio.disabled = 1;
    controls.restore_playback(resume);
    controls.set_audio_state(audio);
    EXPECT_EQ(controls.take_audio_selection(), 0u);
    subtitles.tracks[0].language = "es";
    controls.set_subtitle_state(subtitles);
    EXPECT_EQ(controls.take_subtitle_selection(), 0u);
    request.live = true;
    ptv::PlaybackOsd live(model, request);
    live.set_quality_state(quality);
    EXPECT_EQ(live.input(IPTV_INPUT_OPTIONS, 1), 1);
    EXPECT_EQ(live.input(IPTV_INPUT_UP, 2), 1);
    EXPECT_EQ(live.input(IPTV_INPUT_CIRCLE, 3), 1);
    EXPECT_FALSE(live.quality_selection());
    model.close();
}

TEST_F(ModelTest, AutomaticQualityIsExplicitAndNeedsTwoKnownBitrates)
{
    ptv::Model model(dir_);
    load(model);
    ptv::PlayRequest request;
    request.live = false;
    ptv::PlaybackOsd controls(model, request);
    iptv_player_quality_state_t quality{};
    quality.count = 2;
    quality.variants[0].bandwidth = 2000000;
    controls.set_quality_state(quality);
    controls.input(IPTV_INPUT_OPTIONS, 1);
    controls.input(IPTV_INPUT_UP, 2);    // Quality, the last row.
    controls.input(IPTV_INPUT_CROSS, 3); // At the first variant, which plays.
    for (unsigned i = 0; i < 2; ++i)
        controls.input(IPTV_INPUT_DOWN, 4 + i);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 6), 1);
    EXPECT_FALSE(controls.quality_selection());
    quality.variants[1].bandwidth = 1000000;
    quality.selected = 1;
    controls.set_quality_state(quality);
    EXPECT_EQ(controls.input(IPTV_INPUT_CROSS, 7), 2);
    ASSERT_TRUE(controls.quality_selection());
    EXPECT_EQ(controls.quality_selection()->bandwidth, 1000000u);
    EXPECT_TRUE(controls.auto_quality_selection());
}
