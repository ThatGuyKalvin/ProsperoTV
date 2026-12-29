// ProsperoTV - What the background workers share: turns at the cache files, and freeing.
// Copyright (C) 2026 ThatGuyKalvin
// SPDX-License-Identifier: GPL-3.0-or-later
#include "tv/workers.hpp"
#include "tv/platform.hpp"
#include <algorithm>

namespace ptv
{
std::uint64_t CacheGate::queue(const std::string &path, Use use)
{
    const std::lock_guard lock(mutex_);
    turns_[path].push_back({next_, use});
    return next_++;
}
bool CacheGate::wait(const std::string &path, std::uint64_t turn,
                     const std::function<bool()> &cancelled)
{
    for (;;)
    {
        const bool leave = cancelled();
        {
            const std::lock_guard lock(mutex_);
            auto &turns = turns_[path];
            if (!leave && turns.front().number == turn)
                return true;
            if (leave)
            {
                std::erase_if(turns, [&](const Turn &other) { return other.number == turn; });
                if (turns.empty())
                    turns_.erase(path);
                return false;
            }
        }
        platform::sleep_ms(5);
    }
}
bool CacheGate::try_acquire(const std::string &path, Use use)
{
    const std::lock_guard lock(mutex_);
    if (turns_.contains(path))
        return false;
    turns_[path].push_back({next_++, use});
    return true;
}
void CacheGate::release(const std::string &path)
{
    const std::lock_guard lock(mutex_);
    const auto found = turns_.find(path);
    if (found == turns_.end())
        return;
    found->second.pop_front();
    if (found->second.empty())
        turns_.erase(found);
}

bool CacheGate::held(const std::string &path) const
{
    const std::lock_guard lock(mutex_);
    return turns_.contains(path);
}
bool CacheGate::writing(const std::string &path) const
{
    const std::lock_guard lock(mutex_);
    const auto found = turns_.find(path);
    return found != turns_.end() && found->second.front().use == Use::write;
}
void CacheGate::wait_until_free(const std::string &prefix)
{
    for (;;)
    {
        {
            const std::lock_guard lock(mutex_);
            const auto found = turns_.lower_bound(prefix);
            if (found == turns_.end() || !found->first.starts_with(prefix))
                return;
        }
        platform::sleep_ms(5);
    }
}

Disposer::~Disposer()
{
    wait();
}
void Disposer::add(std::shared_ptr<const void> item)
{
    if (item)
        waiting_.push_back(std::move(item));
}
void Disposer::poll()
{
    if (thread_ && done_.load())
    {
        platform::thread_join(thread_);
        thread_ = nullptr;
    }
    if (thread_ || waiting_.empty())
        return;
    freeing_.swap(waiting_);
    done_.store(false);
    thread_ = platform::thread_start(work, this, 256u * 1024u, "ptv-free");
    if (!thread_)
        freeing_.clear(); // no worker to be had: here, then
}
void Disposer::wait()
{
    if (thread_)
        platform::thread_join(thread_);
    thread_ = nullptr;
    freeing_.clear();
    waiting_.clear();
}
void *Disposer::work(void *self)
{
    auto &disposer = *static_cast<Disposer *>(self);
    disposer.freeing_.clear();
    disposer.done_.store(true);
    return nullptr;
}
} // namespace ptv
