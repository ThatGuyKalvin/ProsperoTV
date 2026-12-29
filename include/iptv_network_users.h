/* ProsperoTV - native PS5 IPTV client derived from ps5-native-app-boilerplate.
 * Copyright (C) 2026 ThatGuyKalvin
 * SPDX-License-Identifier: GPL-3.0-or-later */

#ifndef IPTV_NETWORK_USERS_H
#define IPTV_NETWORK_USERS_H

#include "iptv_http.h"

#include <mutex>

namespace iptv::http
{

// Who is on the network: the first user brings it up, the last one takes it down,
// so one user's shutdown never cuts another's transfer. Each backend keeps its own.
class NetworkUsers
{
  public:
    // The first user runs init(); a failed init is not counted.
    template <class Init> Status Acquire(Init init)
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (users_ == 0)
        {
            const Status status = init();
            if (status != Status::ok)
                return status;
        }
        ++users_;
        return Status::ok;
    }

    // The last user runs term(). False, with nothing done, when there was no user.
    template <class Term> bool Release(Term term)
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (users_ == 0)
            return false;
        if (--users_ == 0)
            term();
        return true;
    }

    unsigned Users() const
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        return users_;
    }

  private:
    mutable std::mutex mutex_;
    unsigned users_ = 0;
};

} // namespace iptv::http

#endif
