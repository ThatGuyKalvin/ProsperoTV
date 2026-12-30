// ProsperoTV - Protocol selection and legacy provider compatibility.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "player_test.h"
#include "iptv_http.h"
#include "tv_http.h"
#include "tv_http_version.hpp"

namespace player_test
{
TEST(HttpVersion, PrefersQuicOnlyOnTlsAndRemembersEachOriginTemporarily)
{
    tv::http::Versions versions;
    constexpr int both = CURL_VERSION_HTTP3 | CURL_VERSION_HTTP2;
    const auto origin = iptv::http::RequestOrigin("HTTPS://Media.example:443/live/list.m3u8?q=1");
    EXPECT_EQ(origin, "https://media.example");
    EXPECT_EQ(versions.choose("http://media.example", both, 0), CURL_HTTP_VERSION_1_1);
    EXPECT_EQ(versions.choose(origin, 0, 0), CURL_HTTP_VERSION_1_1);
    EXPECT_EQ(versions.choose(origin, CURL_VERSION_HTTP2, 0), CURL_HTTP_VERSION_2TLS);
    EXPECT_EQ(versions.choose(origin, both, 0), CURL_HTTP_VERSION_3);
    versions.remember(origin, CURL_HTTP_VERSION_2_0, 10);
    EXPECT_EQ(versions.choose(origin, both, 20), CURL_HTTP_VERSION_2_0);
    EXPECT_EQ(versions.choose("https://media.example:8443", both, 20), CURL_HTTP_VERSION_3);
    versions.remember(origin, CURL_HTTP_VERSION_2_0, 50000);
    EXPECT_EQ(versions.choose(origin, both, 60010), CURL_HTTP_VERSION_3);
    versions.remember(origin, CURL_HTTP_VERSION_1_1, 61000);
    EXPECT_EQ(versions.choose(origin, both, 62000), CURL_HTTP_VERSION_1_1);
    versions.remember(origin, CURL_HTTP_VERSION_3, 63000);
    EXPECT_EQ(versions.choose(origin, both, 64000), CURL_HTTP_VERSION_3);
}

TEST_F(PlayerTest, LegacyVersionRetryPreservesRangeAndDoesNotLeakErrorBody)
{
    using namespace iptv::http;
    server.on("/segment",
              [](const Request &request)
              {
                  Reply reply;
                  reply.status = request.version == "HTTP/1.0" ? 200 : 505;
                  reply.body = std::make_shared<const std::string>(
                      reply.status == 200 ? "012345" : "version rejected");
                  return reply;
              });
    ASSERT_EQ(NetworkInit(), Status::ok);
    RequestHeaders headers;
    headers.byte_offset = 2;
    for (int i = 0; i < 2; ++i)
    {
        StreamRequest stream;
        EXPECT_EQ(OpenStream(server.url("/segment").c_str(), nullptr, &stream, &headers),
                  Status::ok);
        EXPECT_EQ(stream.http_status, 206);
        EXPECT_EQ(stream.size, 6);
        char bytes[16]{};
        std::string data;
        int read;
        while ((read = ReadStream(&stream, bytes, sizeof(bytes))) > 0)
            data.append(bytes, static_cast<std::size_t>(read));
        EXPECT_EQ(read, 0);
        EXPECT_EQ(data, "2345");
        CloseStream(&stream);
    }
    NetworkShutdown();
    const auto requests = server.Requests();
    ASSERT_EQ(requests.size(), 3u);
    EXPECT_EQ(requests[0].version, "HTTP/1.1");
    EXPECT_EQ(requests[1].version, "HTTP/1.0");
    EXPECT_EQ(requests[2].version, "HTTP/1.0");
    for (const auto &request : requests)
        EXPECT_EQ(request.offset, 2);
}

TEST_F(PlayerTest, OnlyRetriesAnExplicitVersionRejectionOnce)
{
    using namespace iptv::http;
    Reply reply;
    reply.status = 403;
    server.on("/denied", reply);
    reply.status = 505;
    server.on("/unsupported", reply);
    ASSERT_EQ(NetworkInit(), Status::ok);
    char body[64]{};
    const auto denied = GetM3u(server.url("/denied").c_str(), body, sizeof(body), sizeof(body) - 1);
    EXPECT_EQ(denied.http_status, 403);
    const auto unsupported =
        GetM3u(server.url("/unsupported").c_str(), body, sizeof(body), sizeof(body) - 1);
    EXPECT_EQ(unsupported.http_status, 505);
    NetworkShutdown();
    EXPECT_EQ(server.Requests("/denied").size(), 1u);
    EXPECT_EQ(server.Requests("/unsupported").size(), 2u);
}

TEST_F(PlayerTest, WaitingForOneBodyDoesNotBlockAnotherReaderOrLoseItsCompletion)
{
    using namespace iptv::http;
    Reply reply;
    reply.body = std::make_shared<const std::string>("abcdef");
    reply.stall_at = 1;
    server.on("/slow", reply);
    reply.stall_at = -1;
    server.on("/fast", reply);

    ASSERT_EQ(NetworkInit(), Status::ok);
    StreamRequest slow;
    EXPECT_EQ(OpenStream(server.url("/slow").c_str(), nullptr, &slow), Status::ok);
    char first = 0;
    EXPECT_EQ(ReadStream(&slow, &first, 1), 1);
    EXPECT_EQ(first, 'a');
    int result = 0;
    std::thread reader([&] { result = ReadStream(&slow, &first, 1); });
    char body[32]{};
    const auto fast = GetM3u(server.url("/fast").c_str(), body, sizeof(body), sizeof(body) - 1);
    EXPECT_EQ(tv_http_abort(slow.request), 0);
    reader.join();
    CloseStream(&slow);
    NetworkShutdown();
    EXPECT_EQ(result, -10042);
    EXPECT_EQ(fast.status, Status::ok);
    EXPECT_STREQ(body, "abcdef");
}
} // namespace player_test
