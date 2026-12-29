/* ProsperoTV - native PS5 IPTV client derived from ps5-native-app-boilerplate.
 * Copyright (C) 2026 BlackBearReloaded
 * SPDX-License-Identifier: GPL-3.0-or-later */

#include "iptv_http.h"

#include <gtest/gtest.h>

#include <cstring>
#include <string>

namespace
{

std::string Describe(iptv::http::Status status, int http_status = 0, int native_error = 0,
                     const char *response = nullptr)
{
    char text[192]{};
    iptv::http::DescribeFailure(status, http_status, native_error, response, text, sizeof(text));
    return text;
}

TEST(IptvHttpTest, DetectsGeoIpBlockCaseInsensitively)
{
    constexpr char response[] = "This channel is GEOIP BLOCKED in your region";
    EXPECT_TRUE(iptv::http::ResponseIndicatesGeographicBlock(response, std::strlen(response)));
    EXPECT_EQ(Describe(iptv::http::Status::http_status_error, 403, 0, response),
              "unavailable in your region (GeoIP blocked; HTTP 403)");
}

TEST(IptvHttpTest, RedirectsKeepPortalCredentialsOnlyOnTheOriginalOrigin)
{
    const iptv::http::RequestHeaders headers{"ProsperoTV", "https://portal.invalid/c/",
                                             "mac=00:11:22:33:44:55", "Bearer token"};
    for (const auto target : {"https://portal.invalid/other", "HTTPS://PORTAL.invalid:443/other"})
    {
        const auto kept =
            iptv::http::HeadersForUrl("https://portal.invalid/server/load.php", target, headers);
        EXPECT_EQ(kept.cookie, headers.cookie);
        EXPECT_EQ(kept.authorization, headers.authorization);
    }
    for (const auto target :
         {"http://portal.invalid/other", "https://cdn.invalid/stream",
          "https://portal.invalid:444/stream", "https://portal.invalid.evil/", "file:///other"})
    {
        const auto kept =
            iptv::http::HeadersForUrl("https://portal.invalid/server/load.php", target, headers);
        EXPECT_EQ(kept.cookie, nullptr);
        EXPECT_EQ(kept.authorization, nullptr);
        EXPECT_EQ(kept.user_agent, headers.user_agent);
    }
}

TEST(IptvHttpTest, PlaylistSegmentCredentialsStayOnTheConfiguredServer)
{
    iptv::http::RequestHeaders headers{};
    headers.authorization = "Basic fixture";
    headers.credential_origin = "http://tv.invalid:9981";
    const auto own = iptv::http::HeadersForUrl("http://tv.invalid:9981/list.m3u8",
                                               "http://tv.invalid:9981/segment.ts", headers);
    EXPECT_EQ(own.authorization, headers.authorization);
    const auto foreign = iptv::http::HeadersForUrl("http://cdn.invalid/segment.ts",
                                                   "http://cdn.invalid/segment.ts", headers);
    EXPECT_EQ(foreign.authorization, nullptr);
    const auto port = iptv::http::HeadersForUrl("http://tv.invalid:9981/list.m3u8",
                                                "http://tv.invalid/segment.ts", headers);
    EXPECT_EQ(port.authorization, nullptr);
}

TEST(IptvHttpTest, PlaylistAndSourceHeadersStayOnTheirOwnOrigins)
{
    using namespace iptv::http;
    const PlaylistHeaders entry{"https://CDN.example:443/index.m3u8", "Origin: list",
                                "Host: video.example\nOrigin: video"};
    RequestHeaders headers;
    headers.credential_origin = "https://source.example/catalog";
    headers.extra_headers = "X-Source: secret";
    headers.playlist = &entry;
    const auto for_url = [&](const char *target)
    { return HeadersForUrl("https://cdn.example/index.m3u8", target, headers); };
    std::vector<NamedHeader> fields;
    ASSERT_TRUE(ExtraHeadersForRequest(for_url("https://cdn.example/segment.ts"), &fields));
    ASSERT_EQ(fields.size(), 2u);
    EXPECT_EQ(fields[0].name, "Host");
    EXPECT_EQ(fields[1].value, "video");
    headers.manifest_request = true;
    ASSERT_TRUE(ExtraHeadersForRequest(for_url("https://cdn.example/variant"), &fields));
    ASSERT_EQ(fields.size(), 1u);
    EXPECT_EQ(fields[0].value, "list");
    for (const auto *other :
         {"http://cdn.example/x", "https://cdn.example:8443/x", "https://other.example/x"})
    {
        ASSERT_TRUE(ExtraHeadersForRequest(for_url(other), &fields));
        EXPECT_TRUE(fields.empty());
    }
    headers.credential_origin = "https://cdn.example";
    headers.extra_headers = "origin: source\nX-Source: keep";
    ASSERT_TRUE(ExtraHeadersForRequest(for_url("https://cdn.example/list"), &fields));
    ASSERT_EQ(fields.size(), 2u);
    EXPECT_EQ(fields[0].value, "list");
    EXPECT_EQ(fields[1].value, "keep");
}

TEST(IptvHttpTest, RejectsInvalidPlaylistPropertiesWithoutRelaxingSourceSettings)
{
    using namespace iptv::http;
    EXPECT_FALSE(ParseExtraHeaders("Host: video.example"));
    for (const auto *bad : {"Origin=x%0d%0aInjected%3A1", "X=a%00b", "Host=bad/path", "X:Y=z",
                            "Connection=close", "Range=bytes%3D1-", "Content-Length=2"})
        EXPECT_EQ(PlaylistHeaderLines("X-Common=ok", bad), "X-Common: ok");
    EXPECT_EQ(PlaylistHeaderLines("X-Token=aa==", "x-token=bb==&X-Other=100%"),
              "x-token: bb==\nX-Other: 100%");
    EXPECT_TRUE(PlaylistHeaderLines({}, "X=" + std::string(1025, 'x')).empty());
}

TEST(IptvHttpTest, DoesNotGuessThatEveryForbiddenResponseIsGeographic)
{
    EXPECT_EQ(Describe(iptv::http::Status::http_status_error, 403, 0, "Forbidden"),
              "access denied by the channel provider (HTTP 403)");
}

TEST(IptvHttpTest, ValidatesTheByteRangeBeforeSeekingInAMovie)
{
    std::int64_t size = -1;
    EXPECT_TRUE(iptv::http::ParseStreamRange("Content-Length: 9000000000\r\n", 200, 0, &size));
    EXPECT_EQ(size, 9000000000);
    EXPECT_FALSE(iptv::http::ParseStreamRange("Content-Length: 1000\r\n", 200, 200, &size));
    EXPECT_TRUE(iptv::http::ParseStreamRange(
        "content-range: bytes 200-999/1000\r\nContent-Length: 800\r\n", 206, 200, &size));
    EXPECT_EQ(size, 1000);
    for (const auto headers :
         {"Content-Range: bytes 0-999/1000\r\n", "Content-Range: bytes 200-1000/1000\r\n",
          "Content-Range: bytes 200-999/1000\r\nContent-Length: 799\r\n",
          "Content-Range: bytes 200-999/1000\r\nContent-Range: bytes 200-999/1000\r\n",
          "Content-Length: 18446744073709551615\r\n"})
        EXPECT_FALSE(iptv::http::ParseStreamRange(headers, 206, 200, &size));
    EXPECT_TRUE(
        iptv::http::ParseStreamRange("Content-Range: bytes 200-999/*\r\n", 206, 200, &size));
    EXPECT_EQ(size, -1);
    EXPECT_TRUE(iptv::http::ParseStreamRange("Transfer-Encoding: chunked\r\n", 200, -1, &size));
    EXPECT_EQ(size, -1);
}

TEST(IptvHttpTest, AcceptsARedundantFullFileRangeButNeverAnIgnoredSeek)
{
    std::int64_t size = -1;
    constexpr auto full =
        "Content-Length: 9000000000\r\nContent-Range: bytes 0-8999999999/9000000000\r\n";
    for (const auto offset : {-1, 0})
    {
        EXPECT_TRUE(iptv::http::ParseStreamRange(full, 200, offset, &size));
        EXPECT_EQ(size, 9000000000);
    }
    EXPECT_FALSE(iptv::http::ParseStreamRange(full, 200, 200, &size));
    for (const auto headers :
         {"Content-Range: bytes 0-499/1000\r\n", "Content-Range: bytes 200-999/1000\r\n",
          "Content-Range: bytes 0-999/*\r\n",
          "Content-Length: 999\r\nContent-Range: bytes 0-999/1000\r\n"})
        EXPECT_FALSE(iptv::http::ParseStreamRange(headers, 200, -1, &size));
}

TEST(IptvHttpTest, ExplainsStandardHttpFailures)
{
    EXPECT_EQ(Describe(iptv::http::Status::http_status_error, 404),
              "stream is offline or no longer exists (HTTP 404)");
    EXPECT_EQ(Describe(iptv::http::Status::http_status_error, 451),
              "unavailable for legal or regional restrictions (HTTP 451)");
    EXPECT_EQ(Describe(iptv::http::Status::http_status_error, 503),
              "the channel provider is unavailable (HTTP 503)");
}

TEST(IptvHttpTest, PreservesNativeConnectionErrorForLogsAndUi)
{
    EXPECT_EQ(Describe(iptv::http::Status::request_failed, 0, -42),
              "connection failed (native error 0xFFFFFFD6)");
}

} // namespace
