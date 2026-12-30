// ProsperoTV - Independent, cancellable artwork downloads.
// Copyright (C) 2026 BlackBearReloaded
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/platform.hpp"
#include "tv_http.h"
#include "update_kit/console_curl.h"
#include <curl/curl.h>

namespace ptv::platform
{
struct ArtConnection
{
    CURL *curl = nullptr;
};
namespace
{
struct Download
{
    ArtSink sink;
    void *sink_context;
    const iptv::http::RequestControl *control;
};
std::size_t receive(char *data, std::size_t size, std::size_t count, void *context)
{
    auto &download = *static_cast<Download *>(context);
    const auto bytes = size * count;
    return download.sink(download.sink_context, reinterpret_cast<const std::uint8_t *>(data), bytes)
               ? bytes
               : 0;
}
int progress(void *context, curl_off_t, curl_off_t, curl_off_t, curl_off_t)
{
    const auto *control = static_cast<Download *>(context)->control;
    return control && control->cancelled && control->cancelled(control->context) ? 1 : 0;
}
} // namespace

ArtConnection *art_connection_open()
{
    CURL *curl = curl_easy_init();
    return curl ? new ArtConnection{curl} : nullptr;
}
void art_connection_close(ArtConnection *connection)
{
    if (!connection)
        return;
    curl_easy_cleanup(connection->curl);
    delete connection;
}

// The handle is reset, so no option of the last transfer carries over; its connection cache
// stays, which keeps a host's connection open for the next picture.
ArtTransfer art_transfer(ArtConnection *connection, const char *url, unsigned connect_timeout_ms,
                         unsigned timeout_ms, ArtSink sink, void *sink_context,
                         const iptv::http::RequestControl *control)
{
    if (!connection || !iptv::http::IsSupportedPlaylistUrl(url) || tv_http_init(0, 0, 0) < 0)
        return {ArtTransfer::End::failed, 0};
    CURL *curl = connection->curl;
    curl_easy_reset(curl);
    Download download{sink, sink_context, control};
    console_curl_setup(curl);
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "ProsperoTV");
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT_MS, static_cast<long>(connect_timeout_ms));
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, static_cast<long>(timeout_ms));
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXCONNECTS, 2L); // per handle: at most two hosts kept open
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &download);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &download);
    const auto result = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    curl_off_t length = -1;
    curl_easy_getinfo(curl, CURLINFO_CONTENT_LENGTH_DOWNLOAD_T, &length);
    ArtTransfer transfer{ArtTransfer::End::failed, static_cast<int>(status), length >= 0};
    switch (result)
    {
    case CURLE_OK:
        transfer.end = ArtTransfer::End::done;
        break;
    case CURLE_WRITE_ERROR:
        transfer.end = ArtTransfer::End::stopped;
        break;
    case CURLE_ABORTED_BY_CALLBACK:
        transfer.end = ArtTransfer::End::cancelled;
        break;
    case CURLE_OPERATION_TIMEDOUT:
        transfer.end = ArtTransfer::End::timed_out;
        break;
    case CURLE_COULDNT_RESOLVE_HOST:
    case CURLE_COULDNT_RESOLVE_PROXY:
    case CURLE_COULDNT_CONNECT:
        transfer.end = ArtTransfer::End::connect_failed;
        break;
    default:
        break;
    }
    return transfer;
}
} // namespace ptv::platform
