// ProsperoTV - gzip asked for only once an Xtream sign-in showed the server sends it.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/model.hpp"
#include "tv/source_hosts.hpp"
#include "tv/vod.hpp"
#include "host_platform.hpp"
#include "iptv_catalog.h"
#include "iptv_xtream.h"
#include "list_shown.hpp"
#include <gtest/gtest.h>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

namespace
{
constexpr char kA[] = "http://a.example.invalid";
constexpr char kB[] = "http://b.example.invalid:8080";

class Gzip : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        host::reset();
        char pattern[] = "/tmp/prosperotv-gzip-XXXXXX";
        dir = mkdtemp(pattern);
        host::set_network(true, "");
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        ptv::SavedSource source{3,
                                2,
                                "Test account",
                                kA,
                                account.username,
                                account.password,
                                {},
                                ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&source));
        // A playlist on the same server.
        ptv::SavedSource playlist{
            5, 1, "Test playlist", m3u_url(), {}, {}, {}, ptv::RefreshSchedule::manual};
        ASSERT_TRUE(library.save_source(&playlist));
        ASSERT_TRUE(library.select_source(3));
        answer(action_url(""), R"({"user_info":{"auth":1,"status":"Active"}})");
        answer(action_url("get_live_categories"), R"([{"category_id":1,"category_name":"A"}])");
        answer(action_url("get_live_streams"),
               R"([{"stream_id":7,"name":"Seven","category_id":1}])");
        answer(action_url("get_vod_categories"), R"([{"category_id":3,"category_name":"M"}])");
        answer(action_url("get_vod_streams"),
               R"([{"stream_id":10,"name":"Ten","container_extension":"mkv","category_id":3}])");
        answer(guide_url(), "<tv></tv>");
        answer(m3u_url(), "#EXTM3U\n#EXTINF:-1,One\nhttp://a.example.invalid/live/1.ts\n");
    }
    void TearDown() override
    {
        host::reset();
        std::filesystem::remove_all(dir);
    }
    void answer(const std::string &url, std::string_view body)
    {
        const auto path = dir + "/response" + std::to_string(number++);
        std::ofstream(path) << body;
        host::set_network_response(url, path);
    }
    std::string action_url(std::string_view action, const char *server = kA) const
    {
        std::string url;
        EXPECT_TRUE(
            iptv::BuildXtreamApiUrl({server, account.username, account.password}, action, &url));
        return url;
    }
    std::string guide_url() const
    {
        std::string url, canonical;
        EXPECT_TRUE(iptv::BuildXtreamGuideUrl(account, &url));
        EXPECT_TRUE(iptv::CanonicalizeStreamUrl(url, &canonical));
        return canonical;
    }
    static std::string m3u_url()
    {
        return std::string(kA) + "/playlist.m3u";
    }
    static bool settle(ptv::Model &model)
    {
        for (int i = 0; i < 1000; ++i)
        {
            model.poll();
            if (!model.refreshing() && !model.guide_refreshing() && !model.vod().busy() &&
                !model.vod().requested() && !model.reading())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }
    // Each request to `url` from `from` on: whether it asked for gzip.
    static std::vector<bool> asked(const std::string &url, std::size_t from = 0)
    {
        std::vector<bool> out;
        const auto requests = host::requests();
        for (std::size_t i = from; i < requests.size(); ++i)
            if (requests[i].url == url)
                out.push_back(requests[i].accept_gzip);
        return out;
    }
    void load_movies(ptv::Model &model)
    {
        model.vod().select(ptv::VodKind::movies);
        ASSERT_TRUE(settle(model));
        ASSERT_EQ(model.vod().catalog().size(), 1u);
    }
    using State = ptv::HostRoutes::GzipState;
    static State state(const ptv::HostRoutes &routes, const char *server)
    {
        return routes.gzip_state(iptv::http::CanonicalOrigin(server));
    }
    // Source 3 on kA and then kB, which answers as kA does.
    void with_two_addresses()
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        std::vector<ptv::SourceHost> hosts(2);
        hosts[0].url = kA;
        hosts[1].url = kB;
        ASSERT_TRUE(library.save_hosts(3, hosts));
        host::mirror_responses(kA, kB);
    }
    std::string body;
    const iptv::http::ListSink sink{[](void *context, const char *data, std::size_t bytes)
                                    {
                                        static_cast<std::string *>(context)->append(data, bytes);
                                        return true;
                                    },
                                    &body};
    const iptv::XtreamCredentials account{kA, "viewer", "secret"};
    std::string dir;
    int number = 0;
    using Asked = std::vector<bool>;
};

TEST_F(Gzip, NotAskedBeforeTheSignInShowedIt)
{
    host::serve_encoding(kA, host::Encoding::gzip);
    // A library downloaded before any sign-in of this session stays plain.
    ptv::HostRoutes routes;
    ptv::VodLibrary library;
    library.set_routes(&routes);
    library.configure(account, dir + "/vod.sqlite3", ptv::RefreshSchedule::manual, {}, {}, {}, 0,
                      3);
    library.select(ptv::VodKind::movies);
    for (int i = 0; i < 2000 && (library.loading() || library.busy() || library.requested()); ++i)
    {
        library.poll(true);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_TRUE(library.loaded());
    EXPECT_EQ(asked(action_url("get_vod_categories")), Asked{false});
    EXPECT_EQ(asked(action_url("get_vod_streams")), Asked{false});
    // The refresh: its sign-in is the first request that asks, and the categories never do.
    const auto from = host::requests().size();
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.has_catalog());
    const auto requests = host::requests();
    ASSERT_GT(requests.size(), from);
    EXPECT_EQ(requests[from].url, action_url(""));
    EXPECT_TRUE(requests[from].accept_gzip);
    EXPECT_EQ(asked(action_url("get_live_categories"), from), Asked{false});
    model.close();
}

TEST_F(Gzip, ASignInAnsweredWithGzipMakesTheListAsk)
{
    host::serve_encoding(kA, host::Encoding::gzip);
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(settle(model));
    ASSERT_EQ(model.channel_count(), 1u);
    EXPECT_EQ(asked(action_url("")), Asked{true});
    EXPECT_EQ(asked(action_url("get_live_streams")), Asked{true});
    // On demand, for the same server: the list asks, its categories do not.
    load_movies(model);
    EXPECT_EQ(asked(action_url("get_vod_categories")), Asked{false});
    EXPECT_EQ(asked(action_url("get_vod_streams")), Asked{true});
    model.close();
}

TEST_F(Gzip, APlainSignInKeepsTheListPlain)
{
    host::serve_encoding(kA, host::Encoding::identity);
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(settle(model));
    ASSERT_EQ(model.channel_count(), 1u);
    EXPECT_EQ(asked(action_url("")), Asked{true});
    EXPECT_EQ(asked(action_url("get_live_streams")), Asked{false});
    load_movies(model);
    EXPECT_EQ(asked(action_url("get_vod_streams")), Asked{false});
    model.close();
}

TEST_F(Gzip, ABrokenSignInIsRepeatedPlainAndNeverAskedAgainThisSession)
{
    host::serve_encoding(kA, host::Encoding::broken);
    {
        ptv::Model model(dir);
        ASSERT_TRUE(opened(model));
        ASSERT_TRUE(settle(model));
        ASSERT_EQ(model.channel_count(), 1u);
        // Asked again at once, plain, and the refresh went on.
        const auto requests = host::requests();
        ASSERT_GE(requests.size(), 4u);
        EXPECT_EQ(requests[0].url, action_url(""));
        EXPECT_TRUE(requests[0].accept_gzip);
        EXPECT_EQ(requests[1].url, action_url(""));
        EXPECT_FALSE(requests[1].accept_gzip);
        EXPECT_EQ(asked(action_url("get_live_streams")), Asked{false});
        // The next refresh and the library stay plain.
        const auto from = host::requests().size();
        model.refresh();
        ASSERT_TRUE(settle(model));
        EXPECT_EQ(asked(action_url(""), from), Asked{false});
        EXPECT_EQ(asked(action_url("get_live_streams"), from), Asked{false});
        load_movies(model);
        EXPECT_EQ(asked(action_url("get_vod_streams")), Asked{false});
        model.close();
    }
    // Nothing is kept: the next session asks once more.
    const auto from = host::requests().size();
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    model.refresh();
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(asked(action_url(""), from), (Asked{true, false}));
    model.close();
}

TEST_F(Gzip, M3uGuideAndStreamsNeverAsk)
{
    host::serve_encoding(kA, host::Encoding::gzip);
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(settle(model));
    ASSERT_EQ(asked(action_url("get_live_streams")), Asked{true});
    model.refresh_guide();
    ASSERT_TRUE(settle(model));
    const auto guide = asked(guide_url());
    ASSERT_FALSE(guide.empty());
    EXPECT_EQ(guide, Asked(guide.size(), false));
    // A playlist on the server that showed gzip.
    model.use_saved_source(5);
    ASSERT_TRUE(list_shown(model));
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(asked(m3u_url()), Asked{false});
    // Only the sign-in and the big lists ever asked.
    for (const auto &request : host::requests())
        if (request.accept_gzip)
            EXPECT_TRUE(request.url == action_url("") ||
                        request.url == action_url("get_live_streams"))
                << request.url;
    model.close();
}

TEST_F(Gzip, RememberedPerOriginNotPerSource)
{
    host::serve_encoding(kA, host::Encoding::gzip);
    host::serve_encoding(kB, host::Encoding::gzip);
    answer(action_url("get_live_streams", kB), "[]");
    const host::NetworkScope network;
    ptv::HostRoutes routes;
    std::vector<char> buffer(4096);
    const auto signed_in =
        ptv::fetch_via_hosts(&routes, 3, action_url(""), buffer.data(), buffer.size(),
                             buffer.size() - 1, nullptr, nullptr, ptv::AskGzip::sign_in);
    ASSERT_EQ(signed_in.status, iptv::http::Status::ok);
    EXPECT_EQ(signed_in.content_encoding, iptv::http::ContentEncoding::gzip);
    EXPECT_EQ(state(routes, kA), State::shown);
    // Another source on that server asks, written however its address is.
    const std::string same = "HTTP://A.EXAMPLE.INVALID:80/player_api.php?username=other&"
                             "password=other&action=get_live_streams";
    answer(same, "[]");
    auto from = host::requests().size();
    (void)ptv::fetch_list_via_hosts(&routes, 9, same, sink, 1u << 20, nullptr, nullptr,
                                    ptv::AskGzip::if_shown);
    EXPECT_EQ(asked(same, from), Asked{true});
    // A gzip reply that is no sign-in is asked for once more, plain, and shows nothing.
    answer(action_url("", kB), "<html>not a panel</html>");
    from = host::requests().size();
    (void)ptv::fetch_via_hosts(&routes, 3, action_url("", kB), buffer.data(), buffer.size(),
                               buffer.size() - 1, nullptr, nullptr, ptv::AskGzip::sign_in);
    EXPECT_EQ(asked(action_url("", kB), from), (Asked{true, false}));
    EXPECT_EQ(state(routes, kB), State::unknown);
    // The same source on a server that has not shown it stays plain.
    from = host::requests().size();
    (void)ptv::fetch_list_via_hosts(&routes, 3, action_url("get_live_streams", kB), sink, 1u << 20,
                                    nullptr, nullptr, ptv::AskGzip::if_shown);
    EXPECT_EQ(asked(action_url("get_live_streams", kB), from), Asked{false});
}

TEST_F(Gzip, EachAddressOfASourceShowsItForItself)
{
    host::serve_encoding(kB, host::Encoding::gzip);
    host::mirror_responses(kA, kB);
    host::set_host_down(kA, true, -10006);
    const host::NetworkScope network;
    ptv::HostRoutes routes;
    std::vector<ptv::SourceHost> hosts(2);
    hosts[0].url = kA;
    hosts[1].url = kB;
    routes.configure(3, hosts);
    std::vector<char> buffer(4096);
    const auto signed_in =
        ptv::fetch_via_hosts(&routes, 3, action_url(""), buffer.data(), buffer.size(),
                             buffer.size() - 1, nullptr, nullptr, ptv::AskGzip::sign_in);
    ASSERT_EQ(signed_in.status, iptv::http::Status::ok);
    // Asked at both; only the address that answered in gzip is remembered.
    EXPECT_EQ(asked(action_url("")), Asked{true});
    EXPECT_EQ(asked(action_url("", kB)), Asked{true});
    EXPECT_EQ(state(routes, kA), State::unknown);
    EXPECT_EQ(state(routes, kB), State::shown);
    // The list, moved to the address that showed it, asks there.
    (void)ptv::fetch_list_via_hosts(&routes, 3, action_url("get_live_streams"), sink, 1u << 20,
                                    nullptr, nullptr, ptv::AskGzip::if_shown);
    EXPECT_EQ(asked(action_url("get_live_streams", kB)), Asked{true});
    // Back on the first address, which never showed it: plain.
    host::set_host_down(kA, false);
    routes.report_ok(3, kA, 1, true);
    const auto from = host::requests().size();
    (void)ptv::fetch_list_via_hosts(&routes, 3, action_url("get_live_streams"), sink, 1u << 20,
                                    nullptr, nullptr, ptv::AskGzip::if_shown);
    EXPECT_EQ(asked(action_url("get_live_streams"), from), Asked{false});
}

TEST_F(Gzip, AListThatCannotBeDecodedIsAskedAgainPlainAndBlamesNoAddress)
{
    with_two_addresses();
    host::serve_encoding(kA, host::Encoding::gzip);
    for (const auto encoding : {host::Encoding::broken, host::Encoding::bomb})
    {
        SCOPED_TRACE(encoding == host::Encoding::broken ? "broken" : "bomb");
        host::serve_encoding(action_url("get_live_streams"), encoding);
        auto from = host::requests().size();
        ptv::Model model(dir); // a session of its own
        ASSERT_TRUE(opened(model));
        ASSERT_TRUE(settle(model));
        ASSERT_EQ(model.channel_count(), 1u);
        EXPECT_EQ(asked(action_url("get_live_streams"), from), (Asked{true, false}));
        EXPECT_TRUE(asked(action_url("get_live_streams", kB), from).empty());
        EXPECT_EQ(model.source_hosts(3)[0].health, ptv::HostHealth::healthy);
        EXPECT_EQ(model.active_source_host(3), kA);
        // Plain for the rest of the session, the sign-in too.
        from = host::requests().size();
        model.refresh();
        ASSERT_TRUE(settle(model));
        EXPECT_EQ(asked(action_url(""), from), Asked{false});
        EXPECT_EQ(asked(action_url("get_live_streams"), from), Asked{false});
        model.close();
        std::filesystem::remove(dir + "/prosperotv-xtream-catalog.sqlite3");
    }
}

TEST_F(Gzip, AListBrokenPartWayFailsOnceAndBlamesNoAddress)
{
    with_two_addresses();
    host::set_network_piece(1);
    host::serve_encoding(kA, host::Encoding::gzip);
    host::serve_encoding(action_url("get_live_streams"), host::Encoding::broken, 5);
    ptv::Model model(dir);
    ASSERT_TRUE(opened(model));
    ASSERT_TRUE(settle(model));
    // What was taken cannot be taken again: this refresh fails, no address is to blame.
    EXPECT_FALSE(model.has_catalog());
    EXPECT_EQ(asked(action_url("get_live_streams")), Asked{true});
    EXPECT_TRUE(asked(action_url("get_live_streams", kB)).empty());
    EXPECT_EQ(model.source_hosts(3)[0].health, ptv::HostHealth::healthy);
    EXPECT_EQ(model.active_source_host(3), kA);
    // The next one is plain and works.
    const auto from = host::requests().size();
    model.refresh();
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(model.channel_count(), 1u);
    EXPECT_EQ(asked(action_url("get_live_streams"), from), Asked{false});
    model.close();
}
} // namespace
