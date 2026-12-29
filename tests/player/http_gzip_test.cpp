// ProsperoTV - Lists asked for in gzip through the console's libcurl code.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "player_test.h"

#include "iptv_http.h"

#include <zlib.h>

namespace player_test
{
namespace
{

// `bytes` of `plain` repeated, gzipped piece by piece (nothing that size is held).
std::string Gzip(const std::string &plain, std::size_t bytes = 0)
{
    if (bytes == 0)
        bytes = plain.size();
    z_stream stream{};
    EXPECT_EQ(deflateInit2(&stream, 9, Z_DEFLATED, 31, 9, Z_DEFAULT_STRATEGY), Z_OK);
    std::string out;
    char room[64 * 1024];
    for (std::size_t sent = 0;;)
    {
        const std::size_t piece = std::min(plain.size(), bytes - sent);
        stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(plain.data()));
        stream.avail_in = static_cast<uInt>(piece);
        sent += piece;
        const int flush = sent == bytes ? Z_FINISH : Z_NO_FLUSH;
        int result = Z_OK;
        do
        {
            stream.next_out = reinterpret_cast<Bytef *>(room);
            stream.avail_out = sizeof(room);
            result = deflate(&stream, flush);
            out.append(room, sizeof(room) - stream.avail_out);
        } while (stream.avail_out == 0 || (flush == Z_FINISH && result != Z_STREAM_END));
        if (flush == Z_FINISH)
            break;
    }
    deflateEnd(&stream);
    return out;
}

class HttpGzipTest : public PlayerTest
{
  protected:
    void SetUp() override
    {
        PlayerTest::SetUp();
        ASSERT_EQ(iptv::http::NetworkInit(), iptv::http::Status::ok);
    }
    void TearDown() override
    {
        iptv::http::NetworkShutdown();
        PlayerTest::TearDown();
    }
    std::string Serve(std::string body, bool gzip = true)
    {
        Reply reply;
        if (gzip)
            reply.headers = "Content-Encoding: gzip\r\n";
        reply.body = std::make_shared<const std::string>(std::move(body));
        server.on("/list", reply);
        return server.url("/list");
    }
    iptv::http::FetchResult Get(const std::string &url, bool ask, std::size_t max_bytes = 4096)
    {
        iptv::http::RequestHeaders headers;
        headers.accept_gzip = ask;
        buffer.assign(max_bytes + 1, '\0');
        return iptv::http::GetM3u(url.c_str(), buffer.data(), buffer.size(), max_bytes, &headers,
                                  nullptr);
    }
    std::vector<char> buffer;
};

constexpr char kAnswer[] = R"({"user_info":{"auth":1}})";

TEST_F(HttpGzipTest, AskedForItIsDecoded)
{
    const auto url = Serve(Gzip(kAnswer));
    const auto result = Get(url, true);
    ASSERT_EQ(result.status, iptv::http::Status::ok) << result.native_error;
    EXPECT_EQ(result.content_encoding, iptv::http::ContentEncoding::gzip);
    EXPECT_EQ(std::string(buffer.data(), result.bytes), kAnswer);
    EXPECT_EQ(server.Requests("/list").back().accept_encoding, "gzip");
}

TEST_F(HttpGzipTest, NotAskedSendsNoHeader)
{
    const auto url = Serve(kAnswer, false);
    const auto result = Get(url, false);
    ASSERT_EQ(result.status, iptv::http::Status::ok);
    EXPECT_EQ(result.content_encoding, iptv::http::ContentEncoding::identity);
    EXPECT_EQ(server.Requests("/list").back().accept_encoding, "");
}

// libcurl's decoder says CURLE_WRITE_ERROR for both: a reply to ask for again plain, not one
// that is too large.
TEST_F(HttpGzipTest, BytesAfterTheStreamOrNoGzipAtAllAreUndecodable)
{
    for (const auto &body : {Gzip(kAnswer) + "\n", std::string("not gzip at all")})
    {
        const auto result = Get(Serve(body), true);
        EXPECT_NE(result.status, iptv::http::Status::response_too_large);
        EXPECT_EQ(result.native_error, iptv::http::kBadContentEncoding);
        EXPECT_TRUE(iptv::http::GzipFailed(result));
    }
}

TEST_F(HttpGzipTest, DecodedPastTheLimitIsTooLarge)
{
    const auto url = Serve(Gzip(std::string(1024, 'a'), 1024 * 1024));
    const auto result = Get(url, true, 64 * 1024);
    EXPECT_EQ(result.status, iptv::http::Status::response_too_large);
    EXPECT_EQ(result.native_error, iptv::http::kDecodedTooLarge);
    EXPECT_FALSE(iptv::http::GzipFailed(result));
    // A list read as it arrives stops there too.
    std::size_t taken = 0;
    const iptv::http::ListSink sink{[](void *context, const char *, std::size_t bytes)
                                    {
                                        *static_cast<std::size_t *>(context) += bytes;
                                        return true;
                                    },
                                    &taken};
    iptv::http::RequestHeaders headers;
    headers.accept_gzip = true;
    const auto list = iptv::http::GetList(url.c_str(), sink, 64 * 1024, &headers, nullptr);
    EXPECT_EQ(list.status, iptv::http::Status::response_too_large);
    EXPECT_LE(taken, 64u * 1024u);
}

// 300 MiB from about 300 KB: each receive inflates on arrival, and libcurl keeps what the request
// cannot take yet. Small receives keep that within its buffer.
TEST_F(HttpGzipTest, AHighlyCompressedListArrivesWhole)
{
    constexpr std::size_t kBytes = 300u * 1024u * 1024u;
    const auto url = Serve(Gzip(std::string(1024 * 1024, '0'), kBytes));
    std::size_t taken = 0;
    const iptv::http::ListSink sink{[](void *context, const char *, std::size_t bytes)
                                    {
                                        *static_cast<std::size_t *>(context) += bytes;
                                        return true;
                                    },
                                    &taken};
    iptv::http::RequestHeaders headers;
    headers.accept_gzip = true;
    const auto result =
        iptv::http::GetList(url.c_str(), sink, iptv::http::kMaxListBytes, &headers, nullptr);
    EXPECT_EQ(result.status, iptv::http::Status::ok) << result.native_error;
    EXPECT_EQ(taken, kBytes);
}

} // namespace
} // namespace player_test
