/*
 * Copyright (c) 2026 Ember
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/.
 */

#pragma once

#include "MapPlayerHandoff.h"
#include "LocalPositionWriter.h"
#include <memory>
#include <mutex>
#include <utility>

namespace ember::map {

// Optional process-local dependency distributed by Fusion during service
// construction. No network endpoint or new authentication. Only an eligible
// in-process session may use the mailbox; the map service owns its state.
class LocalWorldBridge {
    struct Registry {
        std::mutex mutex;
        std::weak_ptr<PlayerHandoff> active;
        std::weak_ptr<LocalPositionWriter> writer;
    };
    std::shared_ptr<Registry> registry_ = std::make_shared<Registry>();

public:
    class Registration {
        friend class LocalWorldBridge;
        std::shared_ptr<Registry> registry_;
        std::shared_ptr<PlayerHandoff> mailbox_;

        Registration(std::shared_ptr<Registry> registry, std::shared_ptr<PlayerHandoff> mailbox)
            : registry_(std::move(registry)), mailbox_(std::move(mailbox)) {}

    public:
        Registration(const Registration&) = delete;
        Registration& operator=(const Registration&) = delete;

        ~Registration() {
            // Stale producers receive stopped, not a different world's mailbox.
            mailbox_->close();
            std::scoped_lock lock(registry_->mutex);
            if(registry_->active.lock() == mailbox_) {
                registry_->active.reset();
            }
        }
    };

    // Character-service registration is separate from the world mailbox:
    // startup and shutdown order guarantee that the DAO outlives writes.
    class WriterRegistration {
        friend class LocalWorldBridge;
        std::shared_ptr<Registry> registry_;
        std::shared_ptr<LocalPositionWriter> writer_;

        WriterRegistration(std::shared_ptr<Registry> registry, std::shared_ptr<LocalPositionWriter> writer)
            : registry_(std::move(registry)), writer_(std::move(writer)) {}

    public:
        WriterRegistration(const WriterRegistration&) = delete;
        WriterRegistration& operator=(const WriterRegistration&) = delete;
        ~WriterRegistration() {
            writer_->close();
            std::scoped_lock lock(registry_->mutex);
            if(registry_->writer.lock() == writer_) {
                registry_->writer.reset();
            }
        }
    };

    [[nodiscard]] std::unique_ptr<WriterRegistration> publish_writer(std::shared_ptr<LocalPositionWriter> writer) {
        if(!writer) {
            return nullptr;
        }
        std::scoped_lock lock(registry_->mutex);
        if(!registry_->writer.expired()) {
            return nullptr;
        }
        auto binding = std::unique_ptr<WriterRegistration>(new WriterRegistration(registry_, writer));
        registry_->writer = writer;
        return binding;
    }

    [[nodiscard]] std::shared_ptr<LocalPositionWriter> acquire_writer() const {
        std::scoped_lock lock(registry_->mutex);
        return registry_->writer.lock();
    }

    [[nodiscard]] std::unique_ptr<Registration> publish(std::shared_ptr<PlayerHandoff> mailbox) {
        if(!mailbox) {
            return nullptr;
        }
        std::scoped_lock lock(registry_->mutex);
        if(!registry_->active.expired()) {
            return nullptr;
        }
        auto binding = std::unique_ptr<Registration>(new Registration(registry_, mailbox));
        registry_->active = mailbox;
        return binding;
    }

    [[nodiscard]] std::shared_ptr<PlayerHandoff> acquire() const {
        std::scoped_lock lock(registry_->mutex);
        return registry_->active.lock();
    }
};

} // map, ember
