// ProsperoTV - Server address failover, health, probes and stored URL rewriting.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/diag.hpp"
#include "tv/model.hpp"
#include "tv/source_hosts.hpp"
#include "tv/vod.hpp"
#include "host_platform.hpp"
#include "iptv_origin.h"
#include "iptv_xtream.h"
#include <gtest/gtest.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <thread>

namespace
{
using iptv::http::FetchResult;
using iptv::http::Status;

constexpr char kA[] = "http://a.example.invalid";
constexpr char kB[] = "http://b.example.invalid:8080";
constexpr char kC[] = "https://c.example.invalid/panel";

TEST(SourceHosts, AddressesMatchByWholeOriginAndBasePath)
{
    constexpr char base[] = "http://tv.example.invalid";
    EXPECT_NE(iptv::UrlOnBase("http://tv.example.invalid/live/u/p/1.ts", base), std::string::npos);
    EXPECT_NE(iptv::UrlOnBase("HTTP://TV.Example.Invalid:80/live/1.ts", base), std::string::npos);
    // A longer host, another port or scheme is another server.
    EXPECT_EQ(iptv::UrlOnBase("http://tv.example.invalid.cdn.example.invalid/live/1.ts", base),
              std::string::npos);
    EXPECT_EQ(iptv::UrlOnBase("http://tv.example.invalid:8080/live/1.ts", base), std::string::npos);
    EXPECT_EQ(iptv::UrlOnBase("https://tv.example.invalid/live/1.ts", base), std::string::npos);
    // A base path matches on a '/' boundary only.
    constexpr char panel[] = "http://tv.example.invalid/x";
    EXPECT_NE(iptv::UrlOnBase("http://tv.example.invalid/x/live/1.ts", panel), std::string::npos);
    EXPECT_NE(iptv::UrlOnBase("http://tv.example.invalid/x?y=1", panel), std::string::npos);
    EXPECT_EQ(iptv::UrlOnBase("http://tv.example.invalid/xyz/live/1.ts", panel), std::string::npos);
    std::string out;
    ASSERT_TRUE(iptv::RebaseUrl("http://tv.example.invalid/x/live/u/p/1.ts?t=1", panel,
                                "https://other.example.invalid:8443/", &out));
    EXPECT_EQ(out, "https://other.example.invalid:8443/live/u/p/1.ts?t=1");
    EXPECT_FALSE(iptv::RebaseUrl("http://tv.example.invalid/xyz/1.ts", panel, kA, &out));
    // The player's reconnect walks the addresses round.
    const std::string bases[] = {kA, kB, kC};
    std::string origin;
    ASSERT_TRUE(
        iptv::NextOriginAlias("http://b.example.invalid:8080/live/1.ts", bases, 3, &out, &origin));
    EXPECT_EQ(out, "https://c.example.invalid/panel/live/1.ts");
    EXPECT_EQ(origin, kC);
    ASSERT_TRUE(iptv::NextOriginAlias(out, bases, 3, &out, &origin));
    EXPECT_EQ(out, "http://a.example.invalid/live/1.ts");
    EXPECT_FALSE(iptv::NextOriginAlias("http://cdn.example.invalid/1.ts", bases, 3, &out, &origin));
    EXPECT_FALSE(iptv::NextOriginAlias("http://a.example.invalid/1.ts", bases, 1, &out, &origin));
}

TEST(SourceHosts, ClassifiesDeadPanelsAsTheNextAddressAndRefusalsAsAnswers)
{
    using ptv::Endpoint;
    using ptv::Verdict;
    const std::string signin = std::string(kA) + "/player_api.php?username=u&password=p";
    const std::string list = signin + "&action=get_live_streams";
    EXPECT_EQ(ptv::endpoint_of(signin), Endpoint::signin);
    EXPECT_EQ(ptv::endpoint_of(list), Endpoint::list);
    EXPECT_EQ(ptv::endpoint_of(std::string(kA) + "/xmltv.php?username=u"), Endpoint::other);
    // A parked domain's page, an empty answer: not a panel.
    EXPECT_FALSE(ptv::signin_shape("<html><body>This domain is parked</body></html>"));
    EXPECT_FALSE(ptv::signin_shape(""));
    EXPECT_TRUE(ptv::signin_shape(R"({"user_info":{"auth":0}})"));
    EXPECT_FALSE(ptv::list_shape("  <html>"));
    EXPECT_TRUE(ptv::list_shape("\xEF\xBB\xBF\n [{}]"));
    const FetchResult ok{Status::ok, 10, 200, 0};
    EXPECT_EQ(ptv::classify(ok, Endpoint::signin, true, false), Verdict::next);
    EXPECT_EQ(ptv::classify(ok, Endpoint::signin, true, true), Verdict::answered);
    EXPECT_EQ(ptv::classify({Status::ok, 0, 200, 0}, Endpoint::list, false, false), Verdict::next);
    // 404 on player_api.php is a dead panel; elsewhere it is an answer.
    const FetchResult missing{Status::http_status_error, 0, 404, 0};
    EXPECT_EQ(ptv::classify(missing, Endpoint::signin, false, true), Verdict::next);
    EXPECT_EQ(ptv::classify(missing, Endpoint::other, false, true), Verdict::answered);
    const FetchResult refused{Status::http_status_error, 0, 403, 0};
    EXPECT_EQ(ptv::classify(refused, Endpoint::signin, false, true), Verdict::answered);
    EXPECT_EQ(ptv::failure_text(refused), "Refused (403)");
    EXPECT_EQ(ptv::classify({Status::http_status_error, 0, 503, 0}, Endpoint::other, false, true),
              Verdict::next);
    const FetchResult dns{Status::request_failed, 0, 0, -10006};
    EXPECT_EQ(ptv::classify(dns, Endpoint::signin, false, true), Verdict::next);
    EXPECT_TRUE(ptv::offline_failure(dns));
    EXPECT_FALSE(ptv::offline_failure({Status::request_failed, 0, 0, -10028}));
    EXPECT_EQ(ptv::classify({Status::request_failed, 0, 0, -10042}, Endpoint::list, false, true),
              Verdict::cancelled);
    EXPECT_EQ(ptv::classify({Status::cancelled, 0, 0, 0}, Endpoint::list, false, true),
              Verdict::cancelled);
    EXPECT_EQ(ptv::classify({Status::read_failed, 9, 200, 0}, Endpoint::list, true, true),
              Verdict::broke);
    EXPECT_EQ(ptv::classify({Status::deadline_exceeded, 0, 0, 0}, Endpoint::list, false, true),
              Verdict::next);
    EXPECT_EQ(ptv::classify({Status::response_too_large, 9, 200, 0}, Endpoint::list, true, true),
              Verdict::answered);
}

std::vector<ptv::SourceHost> three_hosts()
{
    std::vector<ptv::SourceHost> hosts(4);
    hosts[0].url = kA;
    hosts[1].url = kB;
    hosts[2].url = kC;
    hosts[3].url = "http://old.example.invalid";
    hosts[3].flags = ptv::kHostRemoved;
    return hosts;
}

TEST(SourceHosts, OrderPutsTheActiveAddressFirstAndUnhealthyOnesLast)
{
    ptv::HostRoutes routes;
    auto hosts = three_hosts();
    hosts[0].health = ptv::HostHealth::unhealthy;
    hosts[1].enabled = false;
    routes.configure(7, hosts);
    // At start: the first enabled address not stored as failing.
    EXPECT_EQ(routes.active(7), kC);
    EXPECT_EQ(routes.order(7), (std::vector<std::string>{kC, kA}));
    EXPECT_EQ(routes.aliases(7).size(), 4u); // off and removed ones still match stored URLs
    routes.report_ok(7, kA, 1000, true);
    EXPECT_EQ(routes.order(7), (std::vector<std::string>{kA, kC}));
    routes.report_fail(7, kC, 1001, "timed out");
    EXPECT_EQ(routes.hosts(7)[2].health, ptv::HostHealth::unhealthy);
    EXPECT_EQ(routes.hosts(7)[2].failures, 1u);
    const auto dirty = routes.take_dirty();
    EXPECT_EQ(dirty.size(), 2u);
    EXPECT_TRUE(routes.take_dirty().empty());
    // Steady state writes nothing: last_ok only every 15 minutes.
    routes.report_ok(7, kA, 1100, true);
    EXPECT_FALSE(routes.has_dirty());
    routes.report_ok(7, kA, 1000 + 15 * 60, true);
    EXPECT_TRUE(routes.has_dirty());
    // A reply that broke mid-way demotes the address in use.
    routes.report_broke(7, kA, 2000, "connection dropped");
    EXPECT_EQ(routes.active(7), kC);
}

TEST(SourceHosts, StoredUrlsMoveOnlyWhenOnTheSameServer)
{
    const auto hosts = three_hosts();
    std::vector<std::string> aliases;
    for (const auto &host : hosts)
        aliases.push_back(host.url);
    std::string out;
    EXPECT_TRUE(ptv::rebase_to(aliases, kB, "http://old.example.invalid/live/u/p/1.ts", &out));
    EXPECT_EQ(out, "http://b.example.invalid:8080/live/u/p/1.ts");
    EXPECT_FALSE(
        ptv::rebase_to(aliases, kB, "http://a.example.invalid.cdn.example.invalid/1.ts", &out));
    EXPECT_FALSE(ptv::rebase_to(aliases, kB, "http://a.example.invalid:8080/1.ts", &out));
    EXPECT_FALSE(ptv::rebase_to(aliases, kB, "https://c.example.invalid/panelx/1.ts", &out));
    // Playback: a CDN address first, the panel URL on every address, then the alternates.
    const std::vector<std::string> order{kB, kA};
    const auto candidates = ptv::expand_candidates(
        aliases, order,
        {"http://cdn.example.invalid/1.ts", "http://a.example.invalid/live/u/p/1.ts",
         "http://a.example.invalid/live/u/p/1.m3u8", "http://a.example.invalid/live/u/p/1.ts"},
        kA);
    EXPECT_EQ(candidates.urls,
              (std::vector<std::string>{"http://cdn.example.invalid/1.ts",
                                        "http://b.example.invalid:8080/live/u/p/1.ts",
                                        "http://a.example.invalid/live/u/p/1.ts",
                                        "http://b.example.invalid:8080/live/u/p/1.m3u8"}));
    EXPECT_EQ(candidates.origins, (std::vector<std::string>{"", kB, kA, kB}));
    EXPECT_EQ(candidates.bases, order);
    // One address and the URL already on it: unchanged.
    const std::vector<std::string> urls{"http://a.example.invalid/1.ts",
                                        "http://a.example.invalid/1.ts"};
    EXPECT_EQ(ptv::expand_candidates(aliases, {kA}, urls, kA).urls, urls);
    EXPECT_TRUE(ptv::expand_candidates(aliases, {kA}, urls, kA).bases.empty());
}

class SourceHostsTest : public ::testing::Test
{
  protected:
    void SetUp() override
    {
        host::reset();
        char pattern[] = "/tmp/prosperotv-hosts-XXXXXX";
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
        source.extra_headers = "X-Test: 1";
        ASSERT_TRUE(library.save_source(&source));
        std::vector<ptv::SourceHost> hosts(2);
        hosts[0].url = kA;
        hosts[1].url = kB;
        ASSERT_TRUE(library.save_hosts(3, hosts));
        ASSERT_TRUE(library.select_source(3));
        answer(signin_url(kA), R"({"user_info":{"auth":1,"status":"Active"}})");
        answer(action_url(kA, "get_live_categories"), R"([{"category_id":1,"category_name":"A"}])");
        answer(action_url(kA, "get_live_streams"),
               R"([{"stream_id":7,"name":"Seven","category_id":1}])");
        answer(guide_url(kA), "<tv></tv>");
        host::mirror_responses(kA, kB);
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
    std::string signin_url(const char *server) const
    {
        std::string url;
        EXPECT_TRUE(
            iptv::BuildXtreamApiUrl({server, account.username, account.password}, "", &url));
        return url;
    }
    std::string action_url(const char *server, std::string_view action) const
    {
        std::string url;
        EXPECT_TRUE(
            iptv::BuildXtreamApiUrl({server, account.username, account.password}, action, &url));
        return url;
    }
    std::string guide_url(const char *server) const
    {
        std::string url, canonical;
        EXPECT_TRUE(iptv::BuildXtreamGuideUrl({server, account.username, account.password}, &url));
        EXPECT_TRUE(iptv::CanonicalizeStreamUrl(url, &canonical));
        return canonical;
    }
    static bool settle(ptv::Model &model)
    {
        for (int i = 0; i < 1000; ++i)
        {
            model.poll();
            if (!model.refreshing() && !model.guide_refreshing() && !model.probe_busy() &&
                !model.reading())
                return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }
    static long asked(const std::string &url, std::size_t from = 0)
    {
        const auto requests = host::requests();
        return std::count_if(requests.begin() + static_cast<long>(from), requests.end(),
                             [&](const auto &request) { return request.url == url; });
    }
    static long on_server(const char *server, std::size_t from = 0)
    {
        const auto requests = host::requests();
        return std::count_if(requests.begin() + static_cast<long>(from), requests.end(),
                             [&](const auto &request)
                             { return iptv::UrlOnBase(request.url, server) != std::string::npos; });
    }
    std::vector<ptv::SourceHost> stored_hosts() const
    {
        ptv::Library library;
        EXPECT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        for (const auto &source : library.sources())
            if (source.id == 3)
                return source.hosts;
        return {};
    }
    const iptv::XtreamCredentials account{kA, "viewer", "secret"};
    std::string dir;
    int number = 0;
};

TEST_F(SourceHostsTest, AnUnknownServerNameMovesTheRequestToTheNextAddressAndIsRemembered)
{
    host::set_host_down(kA, true, -10006);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.has_catalog());
    // Every request of the refresh was answered by the second address.
    EXPECT_EQ(asked(signin_url(kA)), 1);
    EXPECT_EQ(asked(signin_url(kB)), 1);
    EXPECT_EQ(asked(action_url(kB, "get_live_streams")), 1);
    // The cached channel keeps the primary address; failover never rewrites caches.
    EXPECT_EQ(iptv::UrlOnBase(model.channel(0).url, kA), std::string_view(kA).size());
    auto hosts = model.source_hosts(3);
    ASSERT_EQ(hosts.size(), 2u);
    EXPECT_EQ(hosts[0].health, ptv::HostHealth::unhealthy);
    EXPECT_EQ(hosts[0].last_error, "server name not found");
    EXPECT_EQ(hosts[1].health, ptv::HostHealth::healthy);
    EXPECT_EQ(model.active_source_host(3), kB);
    // Playback starts on the address in use; credentials follow each candidate.
    ASSERT_TRUE(model.play(0));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    ASSERT_EQ(request.urls.size(), 2u);
    EXPECT_EQ(iptv::UrlOnBase(request.urls[0], kB), std::string_view(kB).size());
    EXPECT_EQ(iptv::UrlOnBase(request.urls[1], kA), std::string_view(kA).size());
    EXPECT_EQ(request.origin_for(0), kB);
    EXPECT_EQ(request.origin_for(1), kA);
    EXPECT_EQ(request.host_bases, (std::vector<std::string>{kB, kA}));
    model.report_playback_host(request, 1);
    model.close();
    // Written once, on the change.
    hosts = stored_hosts();
    ASSERT_EQ(hosts.size(), 2u);
    EXPECT_EQ(hosts[0].health, ptv::HostHealth::unhealthy);
    EXPECT_EQ(hosts[0].failures, 1u);
    EXPECT_EQ(hosts[1].health, ptv::HostHealth::healthy);
}

TEST_F(SourceHostsTest, ARefusedSignInNeverMovesOnOrMarksTheAddress)
{
    answer(signin_url(kA), R"({"user_info":{"auth":0,"message":"refused"}})");
    answer(signin_url(kB), R"({"user_info":{"auth":1,"status":"Active"}})");
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        ASSERT_TRUE(settle(model));
        EXPECT_FALSE(model.has_catalog());
        EXPECT_EQ(on_server(kB), 0);
        EXPECT_EQ(model.source_hosts(3)[0].health, ptv::HostHealth::healthy);
        EXPECT_EQ(model.active_source_host(3), kA);
        model.close();
    }
    // 401 with a body is the server's answer too.
    host::set_host_status(kA, 401);
    const auto from = host::requests().size();
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle(model));
    EXPECT_FALSE(model.has_catalog());
    EXPECT_EQ(on_server(kB, from), 0);
    const auto hosts = model.source_hosts(3);
    EXPECT_NE(hosts[0].health, ptv::HostHealth::unhealthy);
    EXPECT_EQ(hosts[0].last_error, "Refused (401)");
    EXPECT_EQ(hosts[1].health, ptv::HostHealth::unknown);
}

std::vector<std::string> g_lines;
std::mutex g_lines_lock; // the workers log too
void keep_line(const char *line)
{
    const std::lock_guard lock(g_lines_lock);
    g_lines.emplace_back(line);
}

std::vector<std::string> host_lines()
{
    const std::lock_guard lock(g_lines_lock);
    std::vector<std::string> lines;
    for (const auto &line : g_lines)
        if (line.find("[hosts]") != std::string::npos)
            lines.push_back(line.substr(line.find("[hosts]")));
    return lines;
}
// The app log, with the diagnostic log off.
class AppLog
{
  public:
    AppLog() : before_(ptv::diag::set_log(keep_line))
    {
        ptv::diag::set_enabled(false);
        const std::lock_guard lock(g_lines_lock);
        g_lines.clear();
    }
    ~AppLog()
    {
        ptv::diag::set_log(before_);
    }

  private:
    ptv::diag::Sink before_;
};

TEST_F(SourceHostsTest, TheNumberTheScreenLeavesOutIsLogged)
{
    const AppLog log;
    host::set_host_status(kA, 401);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle(model));
    model.refresh();
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.check_source_hosts(3));
    for (int i = 0; i < 500 && (model.source_hosts_check(3).total != 0 || model.probe_busy()); ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    model.close();
    // Once, though every request was refused. No address and no login.
    EXPECT_EQ(host_lines(), std::vector<std::string>{"[hosts] an address failed: Refused (401)"});
}

TEST(SourceHosts, EveryErrorIsLoggedOnceARun)
{
    const AppLog log;
    ptv::HostRoutes routes;
    std::vector<ptv::SourceHost> hosts(2);
    hosts[0].url = kA;
    hosts[1].url = kB;
    hosts[1].health = ptv::HostHealth::unhealthy;
    hosts[1].last_error = "Refused (403)"; // saved by an earlier run, which said it in its own log
    routes.configure(3, hosts);
    using Result = ptv::HostRoutes::ProbeResult;
    for (int i = 0; i < 2; ++i)
        routes.report_fail(3, kB, 100, "Refused (403)");
    routes.configure(3, hosts); // the sources were read again
    routes.report_fail(3, kB, 100, "Refused (403)");
    for (int i = 0; i < 2; ++i)
        routes.report_ok(3, kA, 100, true, "Refused (401)");
    for (int i = 0; i < 2; ++i)
        routes.report_fail(3, kA, 100, "server error 503");
    for (int i = 0; i < 2; ++i)
        routes.report_broke(3, kA, 100, "connection dropped");
    for (int i = 0; i < 2; ++i)
        routes.probe_finished({3, kA, false}, Result::failed, 100, "not found (404)");
    for (int i = 0; i < 2; ++i)
        routes.probe_finished({3, kA, false}, Result::refused, 100, {});
    routes.probe_finished({3, kA, false}, Result::offline, 100, "connection refused");
    EXPECT_EQ(host_lines(),
              (std::vector<std::string>{"[hosts] an address failed: Refused (403)",
                                        "[hosts] an address failed: Refused (401)",
                                        "[hosts] an address failed: server error 503",
                                        "[hosts] an address failed: connection dropped",
                                        "[hosts] an address failed: not found (404)",
                                        "[hosts] an address failed: Sign-in refused"}));
}

TEST(SourceHosts, AnAddressThatComesAndGoesDoesNotFillTheLog)
{
    const AppLog log;
    ptv::HostRoutes routes;
    std::vector<ptv::SourceHost> hosts(1);
    hosts[0].url = kA;
    routes.configure(3, hosts);
    using Result = ptv::HostRoutes::ProbeResult;
    const std::string line = "[hosts] an address failed: ";
    for (std::uint64_t now = 1000; now < 1600; now += 10)
    {
        routes.report_fail(3, kA, now, "timed out");
        routes.report_fail(3, kA, now, "server error 503");
        routes.report_ok(3, kA, now, true);
        routes.probe_finished({3, kA, false}, Result::ok, now, {});
    }
    EXPECT_EQ(host_lines(),
              (std::vector<std::string>{line + "timed out", line + "server error 503"}));
    // Without a success, time alone does not repeat it.
    routes.report_fail(3, kA, 9000, "timed out");
    EXPECT_EQ(host_lines().size(), 2u);
    routes.report_ok(3, kA, 9000, true);
    routes.report_fail(3, kA, 9001, "timed out");
    EXPECT_EQ(host_lines().size(), 3u);
    routes.probe_finished({3, kA, false}, Result::ok, 20000, {});
    routes.report_fail(3, kA, 20001, "timed out");
    EXPECT_EQ(host_lines().size(), 4u);
}

TEST(SourceHosts, WhatWasLoggedIsNotSomethingToSave)
{
    const AppLog log;
    ptv::HostRoutes routes;
    std::vector<ptv::SourceHost> hosts(1);
    hosts[0].url = kA;
    hosts[0].health = ptv::HostHealth::healthy;
    hosts[0].last_error = "Refused (401)";
    hosts[0].last_ok = 1000;
    routes.configure(3, hosts);
    routes.report_ok(3, kA, 1001, true, "Refused (401)");
    EXPECT_EQ(host_lines().size(), 1u);
    EXPECT_FALSE(routes.has_dirty());
}

TEST_F(SourceHostsTest, AnOfflineConsoleMarksNothing)
{
    host::set_host_down(kA, true, -10006);
    host::set_host_down(kB, true, -10007);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle(model));
    EXPECT_FALSE(model.has_catalog());
    // One pass over the addresses, then the usual failure.
    EXPECT_EQ(asked(signin_url(kA)), 1);
    EXPECT_EQ(asked(signin_url(kB)), 1);
    for (const auto &host : model.source_hosts(3))
    {
        EXPECT_EQ(host.health, ptv::HostHealth::unknown);
        EXPECT_EQ(host.failures, 0u);
    }
    EXPECT_EQ(model.active_source_host(3), kA);
    model.close();
    for (const auto &host : stored_hosts())
        EXPECT_EQ(host.health, ptv::HostHealth::unknown);
}

TEST_F(SourceHostsTest, ServerErrorsAndDeadPanelPagesMoveOn)
{
    const std::string list = action_url(kA, "get_live_streams");
    answer(action_url(kB, "get_live_streams"),
           R"([{"stream_id":7,"name":"Seven","category_id":1}])");
    for (const int status : {0, 503, 404})
    {
        // 0: a parked domain answers the live list with a web page.
        if (status == 0)
            answer(list, "<html><body>parked</body></html>");
        else
            host::set_host_status(kA, status);
        const auto from = host::requests().size();
        {
            ptv::Model model(dir);
            ASSERT_TRUE(model.open());
            ASSERT_TRUE(settle(model));
            EXPECT_TRUE(model.has_catalog()) << status;
            EXPECT_EQ(asked(action_url(kB, "get_live_streams"), from), 1) << status;
            const auto hosts = model.source_hosts(3);
            EXPECT_EQ(hosts[0].health, ptv::HostHealth::unhealthy) << status;
            EXPECT_EQ(hosts[0].last_error, status == 0     ? "not a server answer"
                                           : status == 503 ? "server error 503"
                                                           : "not found (404)");
            EXPECT_EQ(hosts[1].health, ptv::HostHealth::healthy) << status;
            EXPECT_EQ(model.active_source_host(3), kB) << status;
            model.close();
        }
        // The next case starts from unknown health and no saved list.
        host::set_host_status(kA, 0);
        answer(list, R"([{"stream_id":7,"name":"Seven","category_id":1}])");
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        for (const char *url : {kA, kB})
        {
            ptv::SourceHost fresh;
            fresh.url = url;
            ASSERT_TRUE(library.save_host_health(3, fresh));
        }
        std::filesystem::remove(dir + "/prosperotv-xtream-catalog.sqlite3");
    }
}

TEST_F(SourceHostsTest, StaysOnTheWorkingAddressAndReturnsAfterAProbeWithBackOff)
{
    const std::uint64_t start = 1900000000;
    host::set_unix_time(start);
    host::set_host_down(kA, true, -10007);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle(model));
    ASSERT_EQ(model.active_source_host(3), kB);
    const auto wait = [&](std::uint64_t at)
    {
        host::set_unix_time(at);
        for (int i = 0; i < 20; ++i)
        {
            model.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return settle(model);
    };
    const auto probes = [&] { return asked(signin_url(kA)); };
    ASSERT_EQ(probes(), 1);
    ASSERT_TRUE(wait(start + 60));
    EXPECT_EQ(probes(), 1); // not before two minutes
    ASSERT_TRUE(wait(start + 121));
    EXPECT_EQ(probes(), 2); // still down: four minutes now
    EXPECT_EQ(model.source_hosts(3)[0].failures, 2u);
    EXPECT_EQ(model.active_source_host(3), kB);
    ASSERT_TRUE(wait(start + 121 + 200));
    EXPECT_EQ(probes(), 2);
    host::set_host_down(kA, false);
    ASSERT_TRUE(wait(start + 121 + 241));
    EXPECT_EQ(probes(), 3);
    EXPECT_EQ(model.source_hosts(3)[0].health, ptv::HostHealth::healthy);
    EXPECT_EQ(model.active_source_host(3), kA);
    // With the primary in use again nothing more is probed.
    ASSERT_TRUE(wait(start + 4000));
    EXPECT_EQ(probes(), 3);
    const auto from = host::requests().size();
    model.refresh();
    ASSERT_TRUE(settle(model));
    EXPECT_EQ(asked(signin_url(kA), from), 1);
    EXPECT_EQ(on_server(kB, from), 0);
}

TEST_F(SourceHostsTest, AProbeGivesWayToARefreshAndACancelMarksNothing)
{
    const std::uint64_t start = 1900000000;
    host::set_unix_time(start);
    host::set_host_down(kA, true, -10007);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle(model));
    const auto failures = model.source_hosts(3)[0].failures;
    // Slow answers: the probe is still waiting when the refresh is asked for.
    host::set_network(true, "", 60000);
    host::set_unix_time(start + 200);
    for (int i = 0; i < 50 && !model.probe_busy(); ++i)
        model.poll();
    ASSERT_TRUE(model.probe_busy());
    model.refresh();
    EXPECT_FALSE(model.probe_busy());
    EXPECT_TRUE(model.refreshing());
    // A cancelled refresh marks nothing either.
    model.close();
    const auto hosts = model.source_hosts(3);
    EXPECT_EQ(hosts[0].failures, failures);
    EXPECT_EQ(hosts[1].health, ptv::HostHealth::healthy);
    EXPECT_EQ(hosts[1].failures, 0u);
}

TEST_F(SourceHostsTest, OnDemandAndTheGuideMoveOnToo)
{
    {
        ptv::Model model(dir);
        ASSERT_TRUE(model.open());
        ASSERT_TRUE(settle(model));
        ASSERT_TRUE(model.has_catalog());
        ASSERT_EQ(model.active_source_host(3), kA);
        host::set_host_down(kA, true, -10028);
        const auto from = host::requests().size();
        model.refresh_guide();
        ASSERT_TRUE(model.guide_refreshing());
        ASSERT_TRUE(settle(model));
        EXPECT_EQ(asked(guide_url(kB), from), 1);
        EXPECT_EQ(model.guide_status(), "No programs matched this source's channels.");
        EXPECT_EQ(model.source_hosts(3)[0].health, ptv::HostHealth::unhealthy);
        EXPECT_EQ(model.active_source_host(3), kB);
        model.close();
    }
    // On demand, through the library the Model hands its routes to.
    answer(action_url(kA, "get_vod_categories"), R"([{"category_id":3,"category_name":"M"}])");
    answer(action_url(kA, "get_vod_streams"),
           R"([{"stream_id":10,"name":"Ten","container_extension":"mkv","category_id":3}])");
    ptv::HostRoutes routes;
    std::vector<ptv::SourceHost> hosts(2);
    hosts[0].url = kA;
    hosts[1].url = kB;
    routes.configure(3, hosts);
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
    ASSERT_EQ(library.catalog().size(), 1u);
    // Titles keep the primary address in the cache.
    EXPECT_EQ(iptv::UrlOnBase(library.catalog()[0].url, kA), std::string_view(kA).size());
    EXPECT_EQ(asked(action_url(kB, "get_vod_streams")), 1);
    EXPECT_EQ(routes.hosts(3)[0].health, ptv::HostHealth::unhealthy);
    EXPECT_EQ(routes.active(3), kB);
    // Another source's library, with no routes for its row, goes straight to its server.
    ptv::VodLibrary other;
    other.set_routes(&routes);
    other.configure({"http://a.example.invalid:9000", "viewer", "secret"}, dir + "/other.sqlite3",
                    ptv::RefreshSchedule::manual, {}, {}, {}, 0, 9);
    other.select(ptv::VodKind::movies);
    for (int i = 0; i < 2000 && (other.loading() || other.busy() || other.requested()); ++i)
    {
        other.poll(true);
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_EQ(on_server("http://a.example.invalid:9000"), 1); // its categories, not found
    EXPECT_EQ(routes.hosts(3)[1].failures, 0u);
}

bool keep_text(void *context, const char *data, std::size_t bytes)
{
    static_cast<std::string *>(context)->append(data, bytes);
    return true;
}

TEST_F(SourceHostsTest, AReplyThatHasBegunIsNeverCutByTheAddressCap)
{
    const host::NetworkScope network; // as the worker brings it up
    const std::string body = R"([{"stream_id":7,"name":"Seven","category_id":1}])";
    const auto list = action_url(kA, "get_live_streams");
    ptv::HostRoutes routes;
    std::vector<ptv::SourceHost> one(1);
    one[0].url = kA;
    routes.configure(3, one);
    // The first bytes arrive, then the rest takes longer than the cap.
    host::set_body_stall_us(ptv::kWalkMicros + 1000000u);
    host::set_network_piece(4);
    host::set_monotonic_us(1000000u);
    std::string got;
    const iptv::http::ListSink sink{&keep_text, &got};
    auto result = ptv::fetch_list_via_hosts(&routes, 3, list, sink, 1u << 20, nullptr, nullptr);
    EXPECT_EQ(result.status, Status::ok);
    EXPECT_EQ(got, body);
    host::set_monotonic_us(1000000u);
    std::vector<char> buffer(4096);
    result = ptv::fetch_via_hosts(&routes, 3, list, buffer.data(), buffer.size(),
                                  buffer.size() - 1, nullptr, nullptr);
    EXPECT_EQ(result.status, Status::ok);
    EXPECT_EQ(std::string(buffer.data(), result.bytes), body);
    EXPECT_EQ(routes.hosts(3)[0].health, ptv::HostHealth::healthy);
    EXPECT_EQ(routes.hosts(3)[0].failures, 0u);
}

TEST_F(SourceHostsTest, TheSameEmptyListFromEveryAddressBlamesNoAddress)
{
    const host::NetworkScope network; // as the worker brings it up
    const auto list = action_url(kA, "get_vod_streams");
    ptv::HostRoutes routes;
    std::vector<ptv::SourceHost> hosts(2);
    hosts[0].url = kA;
    hosts[1].url = kB;
    routes.configure(3, hosts);
    std::string got;
    const iptv::http::ListSink sink{&keep_text, &got};
    std::vector<char> buffer(4096);
    for (const char *empty : {"", " \r\n"})
    {
        answer(list, empty); // the second address mirrors the first
        auto result = ptv::fetch_list_via_hosts(&routes, 3, list, sink, 1u << 20, nullptr, nullptr);
        EXPECT_EQ(result.status, Status::ok);
        result = ptv::fetch_via_hosts(&routes, 3, list, buffer.data(), buffer.size(),
                                      buffer.size() - 1, nullptr, nullptr);
        EXPECT_EQ(result.status, Status::ok);
        for (const auto &host : routes.hosts(3))
        {
            EXPECT_EQ(host.health, ptv::HostHealth::unknown);
            EXPECT_EQ(host.failures, 0u);
        }
        EXPECT_EQ(routes.active(3), kA);
    }
    // One dead panel's empty answer still gives way to an address that answers.
    answer(list, "");
    answer(action_url(kB, "get_vod_streams"), "[]");
    got.clear();
    const auto result =
        ptv::fetch_list_via_hosts(&routes, 3, list, sink, 1u << 20, nullptr, nullptr);
    EXPECT_EQ(result.status, Status::ok);
    EXPECT_EQ(got, "[]");
    EXPECT_EQ(routes.hosts(3)[0].health, ptv::HostHealth::unhealthy);
    EXPECT_EQ(routes.hosts(3)[0].last_error, "empty answer");
    EXPECT_EQ(routes.active(3), kB);
}

TEST_F(SourceHostsTest, AnOfflineProbeOrCheckMarksNothingAndKeepsItsWait)
{
    const std::uint64_t start = 1900000000;
    host::set_unix_time(start);
    host::set_host_down(kA, true, -10007);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle(model));
    ASSERT_EQ(model.active_source_host(3), kB);
    ASSERT_EQ(model.source_hosts(3)[0].failures, 1u);
    // Now nothing answers: the console lost its network.
    host::set_host_down(kB, true, -10006);
    const auto wait = [&](std::uint64_t at)
    {
        host::set_unix_time(at);
        for (int i = 0; i < 20; ++i)
        {
            model.poll();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        return settle(model);
    };
    const auto probes = [&] { return asked(signin_url(kA)); };
    ASSERT_TRUE(wait(start + 121));
    EXPECT_EQ(probes(), 2);
    ASSERT_TRUE(wait(start + 121 + 121));
    EXPECT_EQ(probes(), 3); // still two minutes: no longer wait
    auto hosts = model.source_hosts(3);
    EXPECT_EQ(hosts[0].failures, 1u);
    EXPECT_EQ(hosts[1].health, ptv::HostHealth::healthy);
    EXPECT_EQ(model.active_source_host(3), kB);
    // "Check now" while offline finishes and marks nothing either.
    ASSERT_TRUE(model.check_source_hosts(3));
    for (int i = 0; i < 500 && (model.source_hosts_check(3).total != 0 || model.probe_busy()); ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_EQ(model.source_hosts_check(3).total, 0u);
    hosts = model.source_hosts(3);
    EXPECT_EQ(hosts[0].failures, 1u);
    EXPECT_EQ(hosts[1].health, ptv::HostHealth::healthy);
    EXPECT_EQ(hosts[1].failures, 0u);
    model.close();
}

TEST_F(SourceHostsTest, TheProbeWaitsForRecordingsPreviewsAndOtherDownloads)
{
    EXPECT_FALSE(ptv::probe_held(false, false, false));
    EXPECT_TRUE(ptv::probe_held(true, false, false));
    EXPECT_TRUE(ptv::probe_held(false, true, false));
    EXPECT_TRUE(ptv::probe_held(false, false, true));
    const std::uint64_t start = 1900000000;
    host::set_unix_time(start);
    host::set_host_down(kA, true, -10007);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle(model));
    host::set_network(true, "", 60000);
    host::set_unix_time(start + 200);
    // Polls until `done` holds, for a few seconds at most: the probe thread runs on its own.
    const auto poll_until = [&](const auto &done)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        for (model.poll(); !done(); model.poll())
        {
            if (std::chrono::steady_clock::now() > deadline)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return true;
    };
    ASSERT_TRUE(poll_until([&] { return model.probe_busy(); }));
    // A preview, multiview or share stops it at once and holds it back.
    model.block_source_check(true);
    EXPECT_FALSE(model.probe_busy());
    // Still held back once the cancelled thread has ended and nothing else is in the way.
    ASSERT_TRUE(poll_until([&] { return !model.releasing(); }));
    for (int i = 0; i < 50; ++i)
        model.poll();
    EXPECT_FALSE(model.probe_busy());
    model.block_source_check(false);
    EXPECT_TRUE(poll_until([&] { return model.probe_busy(); }));
    model.close();
    EXPECT_EQ(model.source_hosts(3)[0].failures, 1u);
}

// A probe let go is reported before the next one takes an address, or next_probe() hands out the
// same one again: here the let-go probe's thread ends inside the frame, after poll_probe() looked
// for it and before the scheduler admits the next.
TEST_F(SourceHostsTest, TheNextProbeWaitsUntilTheOneLetGoIsReported)
{
    const std::uint64_t start = 1900000000;
    host::set_unix_time(start);
    host::set_host_down(kA, true, -10007);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle(model));
    ASSERT_EQ(model.active_source_host(3), kB);
    host::set_host_down(kA, false); // its probe reaches the transfer
    const auto probes = []
    {
        const auto threads = host::started_threads();
        return std::count_if(threads.begin(), threads.end(),
                             [](const auto &thread) { return thread.name == "iptv-probe"; });
    };
    const auto waited = [](const std::function<bool()> &done)
    {
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (!done())
        {
            if (std::chrono::steady_clock::now() > until)
                return false;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        return true;
    };
    const auto transfer = host::hold({"iptv-probe", "network.transfer"});
    const auto end = host::hold({"iptv-probe", "end"});
    host::set_unix_time(start + 200); // the first address is due for a probe
    for (int i = 0; i < 500 && !host::held(transfer); ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_TRUE(host::held(transfer));
    ASSERT_TRUE(model.probe_busy());
    const auto before = probes();
    model.block_source_check(true);  // let go
    model.block_source_check(false); // and the next one is due at once
    bool ended = false;
    // The frame's first cancel is the scheduler's own, just before it admits.
    host::on_next_cancel(
        [&]
        {
            host::release(transfer);
            ended = waited([&] { return host::held(end); });
            host::release(end);
            std::this_thread::sleep_for(std::chrono::milliseconds(50)); // ended, thread gone
        });
    model.poll();
    ASSERT_TRUE(ended);
    EXPECT_EQ(probes(), before); // queued until the one let go is reported
    for (int i = 0; i < 500 && probes() == before; ++i)
    {
        model.poll();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    EXPECT_EQ(probes(), before + 1);
    ASSERT_TRUE(settle(model));
    model.close();
}

TEST_F(SourceHostsTest, PlaybackCreditsTheAddressThePlayerMovedTo)
{
    host::set_host_down(kA, true, -10006);
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle(model));
    ASSERT_EQ(model.active_source_host(3), kB);
    ASSERT_TRUE(model.play(0));
    ptv::PlayRequest request;
    ASSERT_TRUE(model.take_play_request(&request));
    ASSERT_EQ(request.urls.size(), 2u);
    // The first candidate started on the backup, then the player moved to the primary.
    model.report_playback_host(request, 1, request.urls[1]);
    auto hosts = model.source_hosts(3);
    EXPECT_EQ(hosts[0].health, ptv::HostHealth::healthy);
    EXPECT_EQ(model.active_source_host(3), kA);
    // No move: the candidate's own address.
    model.report_playback_host(request, 1);
    EXPECT_EQ(model.active_source_host(3), kB);
    model.close();
}

TEST_F(SourceHostsTest, AddressEditsKeepOneTurnedOnAndNeverReloadTheChannels)
{
    // A sign-in change turned the backup off.
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(dir + "/prosperotv-library.sqlite3"));
        auto hosts = stored_hosts();
        ASSERT_EQ(hosts.size(), 2u);
        hosts[1].enabled = false;
        hosts[1].flags = ptv::kHostCredentialsChanged;
        ASSERT_TRUE(library.save_hosts(3, hosts));
    }
    ptv::Model model(dir);
    ASSERT_TRUE(model.open());
    ASSERT_TRUE(settle(model));
    ASSERT_TRUE(model.has_catalog());
    // Reading the channel list again would miss its cache.
    std::filesystem::remove(dir + "/prosperotv-xtream-catalog.sqlite3");
    const auto from = host::requests().size();
    const auto live = [&]
    {
        std::vector<std::string> urls;
        for (const auto &host : model.source_hosts(3))
            if (!(host.flags & ptv::kHostRemoved))
                urls.push_back(host.url + (host.enabled ? "" : " off"));
        return urls;
    };
    // The only address on stays.
    EXPECT_FALSE(model.remove_source_host(3, kA));
    EXPECT_FALSE(model.set_source_host_enabled(3, kA, false));
    EXPECT_EQ(model.take_notices().back().title, "Keep at least one address turned on");
    // Turning the backup on again clears the sign-in note.
    ASSERT_TRUE(model.set_source_host_enabled(3, kB, true));
    EXPECT_EQ(model.source_hosts(3)[1].flags & ptv::kHostCredentialsChanged, 0u);
    // Removed: kept hidden, and the primary and the slot's own file follow.
    ASSERT_TRUE(model.remove_source_host(3, kA));
    EXPECT_EQ(live(), (std::vector<std::string>{kB}));
    EXPECT_EQ(model.saved_source(3)->url, kB);
    EXPECT_EQ(model.source_hosts(3).size(), 2u);
    iptv::XtreamCredentials file;
    ASSERT_EQ(iptv::LoadXtreamCredentials(dir + "/prosperotv-xtream-v1.txt", &file),
              iptv::XtreamStatus::ok);
    EXPECT_EQ(file.server_url, kB);
    EXPECT_EQ(file.username, account.username);
    // Not an address, or one already there in another spelling: refused.
    EXPECT_FALSE(model.add_source_host(3, "ftp://x.example.invalid"));
    EXPECT_FALSE(model.add_source_host(3, "HTTP://B.Example.invalid:8080/"));
    EXPECT_EQ(model.take_notices().back().title, "This address is already in the list");
    // Added back, the hidden copy gives way.
    ASSERT_TRUE(model.add_source_host(3, kA));
    EXPECT_EQ(live(), (std::vector<std::string>{kB, kA}));
    EXPECT_EQ(model.source_hosts(3).size(), 2u);
    // An edit keeps the old address hidden, so saved channel addresses on it still move.
    ASSERT_TRUE(model.replace_source_host(3, kA, kC));
    EXPECT_EQ(live(), (std::vector<std::string>{kB, kC}));
    EXPECT_EQ(model.source_hosts(3).size(), 3u);
    ASSERT_TRUE(model.move_source_host(3, kC, -1));
    EXPECT_EQ(model.saved_source(3)->url, kC);
    EXPECT_FALSE(model.move_source_host(3, kC, -1));
    // At most sixteen.
    for (int i = 0; i < 14; ++i)
        ASSERT_TRUE(model.add_source_host(
            3, "http://more" + std::to_string(i) + ".example.invalid"));
    EXPECT_FALSE(model.add_source_host(3, "http://seventeenth.example.invalid"));
    EXPECT_EQ(live().size(), 16u);
    // None of it downloaded or reread the channel list.
    const auto requests = host::requests();
    EXPECT_EQ(std::count_if(requests.begin() + static_cast<long>(from), requests.end(),
                            [](const auto &request)
                            { return request.url.find("action=get_") != std::string::npos; }),
              0);
    EXPECT_TRUE(model.has_catalog());
    model.close();
    // Stored as shown.
    const auto stored = stored_hosts();
    ASSERT_GE(stored.size(), 8u);
    EXPECT_EQ(stored[0].url, kC);
}

TEST(SourceHosts, ServerInfoIsOfferedAsAHintOnly)
{
    iptv::XtreamAuth auth;
    ASSERT_EQ(
        iptv::ParseXtreamAuth(
            R"({"user_info":{"auth":1},"server_info":{"url":"Panel.example.invalid","port":"8080","https_port":"8443","server_protocol":"http"}})",
            &auth),
        iptv::XtreamStatus::ok);
    EXPECT_EQ(auth.server_hint, "http://panel.example.invalid:8080");
    ASSERT_EQ(
        iptv::ParseXtreamAuth(
            R"({"user_info":{"auth":1},"server_info":{"url":"panel.example.invalid","port":80,"https_port":8443,"server_protocol":"https"}})",
            &auth),
        iptv::XtreamStatus::ok);
    EXPECT_EQ(auth.server_hint, "https://panel.example.invalid:8443");
    ASSERT_EQ(
        iptv::ParseXtreamAuth(
            R"({"user_info":{"auth":1},"server_info":{"url":"bad/host","port":"80"}})", &auth),
        iptv::XtreamStatus::ok);
    EXPECT_TRUE(auth.server_hint.empty());
}
} // namespace
