// ProsperoTV - Sharing trust boundaries and profile preservation.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/share_bundle.hpp"
#include "tv/share_tls.hpp"
#include "tv/source_identity.hpp"
#include "tv/platform.hpp"
#include "iptv_user_state.h"
#include "iptv_xtream.h"
#include "host_platform.hpp"
#include <gtest/gtest.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <thread>
#include <filesystem>
#include <fstream>

namespace
{
// Until `done`, for at most 10 s.
bool poll_until(const std::function<bool()> &done)
{
    const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (std::chrono::steady_clock::now() < until)
    {
        if (done())
            return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return false;
}
ptv::SharedLibrary sample()
{
    ptv::SharedLibrary out;
    ptv::SharedSource source;
    source.source = {99,       2,        "Family TV", "https://example.invalid",
                     "viewer", "secret", {},          ptv::RefreshSchedule::weekly};
    source.source.user_agent = "Family player";
    source.source.extra_headers = "X-Test: value";
    source.guide = "https://example.invalid/guide.xml";
    source.mapping["channel-id"] = "guide-id";
    out.sources.push_back(source);
    out.favorites = {"channel-id"};
    out.folders["Family"] = {"channel-id"};
    out.skipped_local = 1;
    return out;
}
bool wait_for(ptv::ShareTls &tls, ptv::SharePhase phase)
{
    for (unsigned i = 0; i < 500; ++i)
    {
        if (tls.status().phase == phase)
            return true;
        if (tls.status().phase == ptv::SharePhase::failed)
            return false;
        ptv::platform::sleep_ms(10);
    }
    return false;
}
TEST(Sharing, RoundtripExcludesLocalIdsAndRejectsTruncationTrailingAndLocalSources)
{
    auto input = sample();
    std::string bytes;
    ASSERT_TRUE(ptv::encode_shared_library(input, bytes));
    ptv::SharedLibrary output;
    ASSERT_TRUE(ptv::decode_shared_library(bytes, output));
    ASSERT_EQ(output.sources.size(), 1u);
    EXPECT_EQ(output.sources[0].source.id, 0);
    EXPECT_EQ(output.sources[0].source.password, "secret");
    EXPECT_EQ(output.sources[0].source.extra_headers, "X-Test: value");
    EXPECT_EQ(output.sources[0].mapping, input.sources[0].mapping);
    EXPECT_EQ(output.skipped_local, 1u);
    EXPECT_EQ(output.folders, input.folders);
    for (std::size_t i = 0; i < bytes.size(); ++i)
        EXPECT_FALSE(ptv::decode_shared_library(std::string_view(bytes).substr(0, i), output));
    EXPECT_FALSE(ptv::decode_shared_library(bytes + "x", output));
    input.sources[0].source.kind = 1;
    input.sources[0].source.url = "/mnt/usb0/private.m3u";
    EXPECT_FALSE(ptv::encode_shared_library(input, bytes));
}
// An Off source is shared off and arrives off; a share with none off keeps the older format.
TEST(Sharing, AnOffSourceArrivesOff)
{
    auto input = sample();
    std::string bytes;
    ASSERT_TRUE(ptv::encode_shared_library(input, bytes));
    EXPECT_FALSE(bytes.starts_with("PTVSHARE3"));
    input.sources[0].off = true;
    ASSERT_TRUE(ptv::encode_shared_library(input, bytes));
    EXPECT_TRUE(bytes.starts_with("PTVSHARE3"));
    ptv::SharedLibrary output;
    ASSERT_TRUE(ptv::decode_shared_library(bytes, output));
    ASSERT_EQ(output.sources.size(), 1u);
    EXPECT_TRUE(output.sources[0].off);
    ptv::SharedLibrary cut;
    for (std::size_t i = 0; i < bytes.size(); ++i)
        EXPECT_FALSE(ptv::decode_shared_library(std::string_view(bytes).substr(0, i), cut));
    char pattern[] = "/tmp/ptv-share-off-XXXXXX";
    const std::string root = mkdtemp(pattern);
    struct Cleanup
    {
        std::string path;
        ~Cleanup()
        {
            std::filesystem::remove_all(path);
        }
    } cleanup{root};
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(root + "/prosperotv-library.sqlite3"));
        ptv::SavedSource reserved{4, 3, "Portal", {}, {}, {}, {}, ptv::RefreshSchedule::daily};
        ASSERT_TRUE(library.save_source(&reserved));
    }
    std::string error;
    ASSERT_TRUE(ptv::import_shared_library(root, output, error)) << error;
    ptv::Library library;
    ASSERT_TRUE(library.open(root + "/prosperotv-library.sqlite3"));
    const auto sources = library.sources();
    ASSERT_EQ(sources.size(), 2u);
    bool off = false;
    for (const auto &prefs : library.source_prefs())
        off = off || (prefs.source == sources[1].id && !prefs.enabled);
    EXPECT_TRUE(off);
}
TEST(Sharing, RequiresFullFingerprintAndRejectsPublicOrInvalidDestination)
{
    std::string normalized;
    EXPECT_FALSE(ptv::share_fingerprint("123456", normalized));
    EXPECT_TRUE(ptv::share_fingerprint(std::string(64, 'a'), normalized));
    EXPECT_EQ(normalized, std::string(64, 'A'));
    ptv::ShareTls sender;
    EXPECT_FALSE(sender.transmit("8.8.8.8", 18127, std::string(64, 'A'), "data"));
    EXPECT_FALSE(sender.transmit("127.0.0.1", 0, std::string(64, 'A'), "data"));
}
TEST(Sharing, BoundsSourcesMappingsAndWireBytes)
{
    auto library = sample();
    std::string bytes;
    library.sources.resize(129, library.sources.front());
    EXPECT_FALSE(ptv::encode_shared_library(library, bytes));
    library = sample();
    for (unsigned i = 0; i < 4097; ++i)
        library.sources[0].mapping[std::to_string(i)] = "guide-id";
    EXPECT_FALSE(ptv::encode_shared_library(library, bytes));
    EXPECT_FALSE(ptv::decode_shared_library(std::string(ptv::share_byte_limit + 1, 'x'), library));
}
TEST(Sharing, ListenerExpiresWithoutAConnection)
{
    struct ResetClock
    {
        ~ResetClock()
        {
            host::set_monotonic_us(0);
        }
    } reset;
    host::set_monotonic_us(1000000);
    ptv::ShareTls receiver;
    ASSERT_TRUE(receiver.receive(0));
    ASSERT_TRUE(wait_for(receiver, ptv::SharePhase::listening));
    host::set_monotonic_us(182000000);
    ASSERT_TRUE(wait_for(receiver, ptv::SharePhase::failed));
    EXPECT_TRUE(receiver.take_payload().empty());
}
TEST(Sharing, PinnedTlsRequiresReceiverApprovalAndTransfersExactBytes)
{
    ptv::ShareTls receiver, sender;
    ASSERT_TRUE(receiver.receive(0));
    ASSERT_TRUE(wait_for(receiver, ptv::SharePhase::listening));
    const auto ready = receiver.status();
    const std::string payload("sensitive\0account", 17);
    ASSERT_TRUE(sender.transmit("127.0.0.1", ready.port, ready.fingerprint, payload));
    ASSERT_TRUE(wait_for(receiver, ptv::SharePhase::approval));
    EXPECT_TRUE(receiver.take_payload().empty());
    EXPECT_NE(sender.status().phase, ptv::SharePhase::ready);
    receiver.approve();
    ASSERT_TRUE(wait_for(receiver, ptv::SharePhase::ready));
    ASSERT_TRUE(wait_for(sender, ptv::SharePhase::ready));
    EXPECT_EQ(receiver.take_payload(), payload);
    EXPECT_TRUE(receiver.take_payload().empty());
}
TEST(Sharing, CompletedTransferCanImmediatelyReuseTheSameListeningPort)
{
    ptv::ShareTls receiver, sender;
    unsigned port = 0;
    for (unsigned attempt = 0; attempt < 3; ++attempt)
    {
        ASSERT_TRUE(receiver.receive(port));
        ASSERT_TRUE(wait_for(receiver, ptv::SharePhase::listening)) << attempt;
        const auto ready = receiver.status();
        if (port)
            EXPECT_EQ(ready.port, port);
        port = ready.port;
        ASSERT_NE(port, 0u);
        const auto payload = "library-" + std::to_string(attempt);
        ASSERT_TRUE(sender.transmit("127.0.0.1", port, ready.fingerprint, payload));
        ASSERT_TRUE(wait_for(receiver, ptv::SharePhase::approval));
        receiver.approve();
        ASSERT_TRUE(wait_for(receiver, ptv::SharePhase::ready));
        ASSERT_TRUE(wait_for(sender, ptv::SharePhase::ready));
        EXPECT_EQ(receiver.take_payload(), payload);
        receiver.cancel();
        sender.cancel();
    }
}
TEST(Sharing, LocalDestinationsDoNotAssumeAnEightBitHostSubnet)
{
    for (const char *address : {"127.0.0.0", "127.0.0.255"})
    {
        ptv::ShareTls receiver, sender;
        ASSERT_TRUE(receiver.receive(0));
        ASSERT_TRUE(wait_for(receiver, ptv::SharePhase::listening));
        const auto ready = receiver.status();
        ASSERT_TRUE(sender.transmit(address, ready.port, ready.fingerprint, "local-library"));
        ASSERT_TRUE(wait_for(receiver, ptv::SharePhase::approval));
        receiver.approve();
        ASSERT_TRUE(wait_for(receiver, ptv::SharePhase::ready));
        ASSERT_TRUE(wait_for(sender, ptv::SharePhase::ready));
        EXPECT_EQ(receiver.take_payload(), "local-library");
    }
}
TEST(Sharing, WrongPinSendsNoPayloadAndCancelEndsPendingReceiver)
{
    ptv::ShareTls receiver, sender;
    ASSERT_TRUE(receiver.receive(0));
    ASSERT_TRUE(wait_for(receiver, ptv::SharePhase::listening));
    const auto ready = receiver.status();
    ASSERT_TRUE(sender.transmit("127.0.0.1", ready.port, std::string(64, '0'), "secret"));
    ASSERT_TRUE(wait_for(sender, ptv::SharePhase::failed));
    EXPECT_TRUE(receiver.take_payload().empty());
    receiver.cancel();
    EXPECT_EQ(receiver.status().phase, ptv::SharePhase::cancelled);
}
// 1h: a share job run at once; dismissing the sheet lets it go.
TEST(Sharing, DismissDoesNotWaitForTheTransfer)
{
    ptv::ShareTls receiver;
    const auto held = host::hold({"ptv-share", "start"});
    ASSERT_TRUE(receiver.receive(0));
    ASSERT_TRUE(poll_until([&] { return host::held(held); }));
    EXPECT_EQ(receiver.status().phase, ptv::SharePhase::starting);
    std::atomic<bool> returned{false};
    std::thread watchdog(
        [&]
        {
            for (unsigned i = 0; i < 200 && !returned.load(); ++i)
                std::this_thread::sleep_for(std::chrono::milliseconds(5));
            host::release(held); // a cancel that waits is let go, so the test fails, not hangs
        });
    receiver.cancel();
    EXPECT_TRUE(host::held(held)); // returned with the job still held
    returned.store(true);
    watchdog.join();
    EXPECT_EQ(receiver.status().phase, ptv::SharePhase::cancelled);
    EXPECT_TRUE(receiver.take_payload().empty());
    // A new one listens at once, beside the one let go.
    ASSERT_TRUE(receiver.receive(0));
    ASSERT_TRUE(wait_for(receiver, ptv::SharePhase::listening));
}
// 1h, O4: a port still held, as by a listener let go a moment ago, is waited for.
TEST(Sharing, AListenerWaitsForItsPortToBeFree)
{
    const int other = socket(AF_INET, SOCK_STREAM, 0);
    ASSERT_GE(other, 0);
    const int reuse = 1;
    ASSERT_EQ(setsockopt(other, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse)), 0);
    sockaddr_in address{};
    address.sin_family = AF_INET;
    ASSERT_EQ(bind(other, reinterpret_cast<sockaddr *>(&address), sizeof(address)), 0);
    ASSERT_EQ(listen(other, 1), 0);
    socklen_t size = sizeof(address);
    ASSERT_EQ(getsockname(other, reinterpret_cast<sockaddr *>(&address), &size), 0);
    const unsigned port = ntohs(address.sin_port);
    ptv::ShareTls receiver;
    const auto waiting = host::hold({"ptv-share", "bind.wait"});
    ASSERT_TRUE(receiver.receive(port));
    ASSERT_TRUE(poll_until([&] { return host::held(waiting); }));
    EXPECT_EQ(receiver.status().phase, ptv::SharePhase::starting);
    close(other);
    host::release(waiting);
    ASSERT_TRUE(wait_for(receiver, ptv::SharePhase::listening));
    EXPECT_EQ(receiver.status().port, port);
    receiver.cancel();
}
TEST(Sharing, ImportSkipsAnAccountWhoseAddressWasEditedHere)
{
    char pattern[] = "/tmp/ptv-share-XXXXXX";
    const std::string root = mkdtemp(pattern);
    struct Cleanup
    {
        std::string path;
        ~Cleanup()
        {
            std::filesystem::remove_all(path);
        }
    } cleanup{root};
    const auto database = root + "/prosperotv-library.sqlite3";
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(database));
        ptv::SavedSource reserved{4, 3, "Portal", {}, {}, {}, {}, ptv::RefreshSchedule::daily};
        ASSERT_TRUE(library.save_source(&reserved));
        auto account = sample().sources[0].source;
        account.id = 0;
        ASSERT_TRUE(library.save_source(&account));
        account.url = "https://moved.example.invalid";
        ASSERT_TRUE(library.save_source(&account));
    }
    std::string error;
    ASSERT_TRUE(ptv::import_shared_library(root, sample(), error)) << error;
    ptv::Library library;
    ASSERT_TRUE(library.open(database));
    const auto sources = library.sources();
    ASSERT_EQ(sources.size(), 2u);
    EXPECT_EQ(sources[1].url, "https://moved.example.invalid");
    EXPECT_TRUE(library.folder_channels("Family").contains("channel-id"));
}
TEST(Sharing, ImportRemapsIdsMergesFavoritesAndPreservesDestinationProfile)
{
    char pattern[] = "/tmp/ptv-share-XXXXXX";
    const std::string root = mkdtemp(pattern);
    struct Cleanup
    {
        std::string path;
        ~Cleanup()
        {
            std::filesystem::remove_all(path);
        }
    } cleanup{root};
    const auto database = root + "/prosperotv-library.sqlite3";
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(database));
        ptv::SavedSource reserved{4, 3, "Portal", {}, {}, {}, {}, ptv::RefreshSchedule::daily};
        ASSERT_TRUE(library.save_source(&reserved));
        ASSERT_TRUE(library.select_source(4));
        ASSERT_TRUE(library.add_folder("Existing"));
        ASSERT_TRUE(library.put_in_folder("Existing", "old-id", true));
    }
    for (auto file :
         {"prosperotv-parental-v1.txt", "prosperotv-interface-v1.txt", "remote-pairing.txt"})
        std::ofstream(root + "/" + file) << "destination-private-data";
    ASSERT_EQ(iptv::SaveFavorites(root + "/iptv-favorites-v1.bin", {"old-id"}),
              iptv::UserStateStatus::ok);
    std::string error;
    ASSERT_TRUE(ptv::import_shared_library(root, sample(), error)) << error;
    ASSERT_TRUE(ptv::import_shared_library(root, sample(), error)) << error;
    ptv::Library library;
    ASSERT_TRUE(library.open(database));
    auto sources = library.sources();
    ASSERT_EQ(sources.size(), 2u);
    EXPECT_EQ(sources[1].id, 5);
    const auto identity = [](const ptv::SavedSource &source)
    {
        const iptv::XtreamCredentials account{source.url, source.username, source.password};
        iptv::Catalog catalog;
        EXPECT_EQ(iptv::ParseXtreamLiveStreams(
                      R"([{"stream_id":42,"name":"Family channel","category_id":1}])", account, {},
                      iptv::XtreamSourceId(account), &catalog),
                  iptv::XtreamStatus::ok);
        return catalog.size() ? std::string(catalog[0].id) : std::string{};
    };
    const auto original_id = identity(sample().sources[0].source);
    EXPECT_FALSE(original_id.empty());
    EXPECT_EQ(identity(sources[1]), original_id);
    EXPECT_EQ(library.selected_source(), 4);
    EXPECT_EQ(library.guide_mapping(5).at("channel-id"), "guide-id");
    EXPECT_TRUE(library.folder_channels("Existing").contains("old-id"));
    EXPECT_TRUE(library.folder_channels("Family").contains("channel-id"));
    std::vector<std::string> favorites;
    ASSERT_EQ(iptv::LoadFavorites(root + "/iptv-favorites-v1.bin", &favorites),
              iptv::UserStateStatus::ok);
    EXPECT_EQ(favorites, (std::vector<std::string>{"old-id", "channel-id"}));
    for (auto file :
         {"prosperotv-parental-v1.txt", "prosperotv-interface-v1.txt", "remote-pairing.txt"})
    {
        std::ifstream in(root + "/" + file);
        std::string content;
        in >> content;
        EXPECT_EQ(content, "destination-private-data");
    }
    EXPECT_FALSE(std::filesystem::exists(root + "/prosperotv-restore-journal.sqlite3"));
    ASSERT_TRUE(library.close());
    auto favorite_bundle = sample();
    favorite_bundle.favorites = {original_id};
    ASSERT_TRUE(ptv::import_shared_library(root, favorite_bundle, error)) << error;
    ASSERT_EQ(iptv::LoadFavorites(root + "/iptv-favorites-v1.bin", &favorites),
              iptv::UserStateStatus::ok);
    ASSERT_TRUE(library.open(database));
    sources = library.sources();
    EXPECT_NE(std::find(favorites.begin(), favorites.end(), identity(sources[1])), favorites.end());
}
TEST(Sharing, ImportRollsBackNewSourcesWhenFavoritesCannotBeMerged)
{
    char pattern[] = "/tmp/ptv-share-rollback-XXXXXX";
    const std::string root = mkdtemp(pattern);
    struct Cleanup
    {
        std::string path;
        ~Cleanup()
        {
            std::filesystem::remove_all(path);
        }
    } cleanup{root};
    const auto database = root + "/prosperotv-library.sqlite3";
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(database));
        ptv::SavedSource reserved{4, 3, "Portal", {}, {}, {}, {}, ptv::RefreshSchedule::daily};
        ASSERT_TRUE(library.save_source(&reserved));
    }
    std::ofstream(root + "/iptv-favorites-v1.bin") << "invalid-existing-favorites";
    std::string error;
    EXPECT_FALSE(ptv::import_shared_library(root, sample(), error));
    ptv::Library library;
    ASSERT_TRUE(library.open(database));
    ASSERT_EQ(library.sources().size(), 1u);
    EXPECT_TRUE(library.folders().empty());
    std::ifstream original(root + "/iptv-favorites-v1.bin");
    std::string contents;
    original >> contents;
    EXPECT_EQ(contents, "invalid-existing-favorites");
    EXPECT_FALSE(std::filesystem::exists(root + "/prosperotv-restore-journal.sqlite3"));
}
TEST(Sharing, AnAccountWithAnEditedAddressTravelsWithItsIdentity)
{
    char pattern[] = "/tmp/ptv-share-identity-XXXXXX";
    const std::string root = mkdtemp(pattern);
    struct Cleanup
    {
        std::string path;
        ~Cleanup()
        {
            std::filesystem::remove_all(path);
        }
    } cleanup{root};
    // A plain library still writes the first format.
    auto plain = sample();
    std::string bytes;
    ASSERT_TRUE(ptv::encode_shared_library(plain, bytes));
    EXPECT_TRUE(bytes.starts_with("PTVSHARE1"));
    plain.sources[0].source.fingerprint = ptv::legacy_fingerprint(plain.sources[0].source);
    const auto host = [](std::string url, bool enabled = true)
    {
        ptv::SourceHost out;
        out.url = std::move(url);
        out.enabled = enabled;
        return out;
    };
    plain.sources[0].source.hosts = {host(plain.sources[0].source.url)};
    ASSERT_TRUE(ptv::encode_shared_library(plain, bytes));
    EXPECT_TRUE(bytes.starts_with("PTVSHARE1"));

    // An edited address and a backup need the second, which keeps both.
    auto edited = sample();
    auto &account = edited.sources[0].source;
    const auto identity = ptv::legacy_fingerprint(account);
    account.url = "https://moved.example.invalid";
    account.fingerprint = identity;
    account.hosts = {host(account.url), host("https://backup.example.invalid", false)};
    ASSERT_TRUE(ptv::encode_shared_library(edited, bytes));
    EXPECT_TRUE(bytes.starts_with("PTVSHARE2"));
    ptv::SharedLibrary decoded;
    ASSERT_TRUE(ptv::decode_shared_library(bytes, decoded));
    ASSERT_EQ(decoded.sources.size(), 1u);
    EXPECT_EQ(decoded.sources[0].source.fingerprint, identity);
    ASSERT_EQ(decoded.sources[0].source.hosts.size(), 2u);
    EXPECT_EQ(decoded.sources[0].source.hosts[1].url, "https://backup.example.invalid");
    EXPECT_FALSE(decoded.sources[0].source.hosts[1].enabled);
    for (std::size_t i = 0; i < bytes.size(); ++i)
        EXPECT_FALSE(ptv::decode_shared_library(std::string_view(bytes).substr(0, i), decoded));

    const auto database = root + "/prosperotv-library.sqlite3";
    {
        ptv::Library library;
        ASSERT_TRUE(library.open(database));
        ptv::SavedSource reserved{4, 3, "Portal", {}, {}, {}, {}, ptv::RefreshSchedule::daily};
        ASSERT_TRUE(library.save_source(&reserved));
    }
    ASSERT_TRUE(ptv::decode_shared_library(bytes, decoded));
    std::string error;
    ASSERT_TRUE(ptv::import_shared_library(root, decoded, error)) << error;
    // The same account again, even as the first format, is skipped.
    ASSERT_TRUE(ptv::import_shared_library(root, sample(), error)) << error;
    ptv::Library library;
    ASSERT_TRUE(library.open(database));
    const auto sources = library.sources();
    ASSERT_EQ(sources.size(), 2u);
    EXPECT_EQ(sources[1].url, "https://moved.example.invalid");
    EXPECT_EQ(sources[1].fingerprint, identity); // shared channel IDs match here too
    ASSERT_EQ(sources[1].hosts.size(), 2u);
    EXPECT_EQ(sources[1].hosts[1].url, "https://backup.example.invalid");
    EXPECT_FALSE(sources[1].hosts[1].enabled);
}
} // namespace
