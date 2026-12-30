// ProsperoTV - One connection, explicit approval, certificate-pinned TLS.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>

namespace ptv
{
enum class SharePhase
{
    idle,
    starting,
    listening,
    approval,
    transferring,
    ready,
    failed,
    cancelled
};
struct ShareStatus
{
    SharePhase phase = SharePhase::idle;
    std::string fingerprint, peer, error;
    unsigned port = 0;
};
bool share_fingerprint(std::string_view input, std::string &normalized);
namespace jobs
{
class Scheduler;
}
// One transfer at a time, as a share job run at once: cancel() lets it go and returns.
class ShareTls
{
  public:
    // Null: a scheduler of its own (tests), which ~ShareTls waits for.
    explicit ShareTls(jobs::Scheduler *jobs = nullptr);
    ~ShareTls();
    ShareTls(const ShareTls &) = delete;
    ShareTls &operator=(const ShareTls &) = delete;
    bool receive(unsigned port = 18127);
    bool transmit(std::string address, unsigned port, std::string fingerprint, std::string payload);
    void approve();
    void cancel();
    ShareStatus status() const;
    std::string take_payload();
    struct Job;

  private:
    jobs::Scheduler &jobs();
    bool start(std::shared_ptr<Job> job);
    jobs::Scheduler *jobs_;
    std::unique_ptr<jobs::Scheduler> own_;
    std::shared_ptr<Job> job_;
    ShareStatus status_; // once job_ is let go
};
} // namespace ptv
