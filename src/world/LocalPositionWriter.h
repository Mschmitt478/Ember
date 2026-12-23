/*
 * Copyright (c) 2026 Ember
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */
#pragma once

#include "MapPlayerState.h"
#include <shared/database/objects/CharacterPosition.h>
#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <thread>

namespace ember::map {

// Process-local bounded write executor. The character service owns the
// registration and drains it before releasing the DAO. A queued/running
// save retains the admitted lease: another owner cannot attach while that
// save could still modify the character row. No RPC endpoint is added.
class LocalPositionWriter {
public:
    enum class Result { saved, conflict, invalid, full, stopped, failed };
    using Write = std::function<bool(const dal::PositionCheckpoint&)>;

    explicit LocalPositionWriter(Write writer, std::size_t capacity = 16)
        : write_(std::move(writer)), capacity_(capacity),
          worker_([this] { run(); }) {}

    ~LocalPositionWriter() { close(); }
    LocalPositionWriter(const LocalPositionWriter&) = delete;
    LocalPositionWriter& operator=(const LocalPositionWriter&) = delete;

    [[nodiscard]] std::future<Result> submit(dal::PositionCheckpoint checkpoint,
        std::weak_ptr<const PlayerLease> owner) {
        Request request{checkpoint, owner.lock(), {}};
        auto future = request.done.get_future();
        std::scoped_lock lock(mutex_);
        if(closed_) {
            request.done.set_value(Result::stopped);
        } else if(!request.lease || !checkpoint.valid() || checkpoint.before == checkpoint.after) {
            request.done.set_value(Result::invalid);
        } else if(pending_.size() >= capacity_) {
            request.done.set_value(Result::full);
        } else {
            pending_.push_back(std::move(request));
            changed_.notify_one();
        }
        return future;
    }

    // Drain accepted work, reject new work, and join before its backend
    // can disappear. Retained references cannot submit to a closed writer.
    void close() {
        std::call_once(closing_, [this] {
            {
                std::scoped_lock lock(mutex_);
                closed_ = true;
            }
            changed_.notify_one();
            worker_.join();
        });
    }

private:
    struct Request {
        dal::PositionCheckpoint checkpoint;
        std::shared_ptr<const PlayerLease> lease;
        std::promise<Result> done;
    };

    void run() {
        for(;;) {
            std::unique_lock lock(mutex_);
            changed_.wait(lock, [this] { return closed_ || !pending_.empty(); });
            if(pending_.empty()) {
                return;
            }
            auto request = std::move(pending_.front());
            pending_.pop_front();
            lock.unlock();
            Result result = Result::failed;
            try {
                result = write_(request.checkpoint) ? Result::saved : Result::conflict;
            } catch(...) {
                // The result is explicit; no credentials or SQL text are logged.
            }
            request.lease.reset();
            request.done.set_value(result);
        }
    }

    Write write_;
    const std::size_t capacity_;
    std::mutex mutex_;
    std::condition_variable changed_;
    std::deque<Request> pending_;
    bool closed_ = false;
    std::once_flag closing_;
    std::jthread worker_;
};

} // map, ember
