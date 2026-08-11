#include "cardingest/scheduler/import_scheduler.hpp"

#include <algorithm>
#include <stdexcept>

namespace cardingest {

ImportScheduler::ImportScheduler(std::size_t workerCount) {
    if (workerCount == 0) {
        const auto hardware = std::thread::hardware_concurrency();
        workerCount = std::clamp<std::size_t>(hardware == 0 ? 2 : hardware / 2, 1, 4);
    }
    workerCount_ = workerCount;
    workers_.reserve(workerCount_);
    for (std::size_t index = 0; index < workerCount_; ++index) {
        workers_.emplace_back([this](const std::stop_token token) { run(token); });
    }
}

ImportScheduler::~ImportScheduler() {
    shutdown();
}

std::future<void> ImportScheduler::submit(std::string deviceId, Task task) {
    return submit(std::move(deviceId), {}, false, std::move(task));
}

std::future<void> ImportScheduler::submit(
    std::string deviceId,
    std::string destinationId,
    const bool serializeDestination,
    Task task) {
    if (deviceId.empty()) throw std::invalid_argument("Scheduled import requires a device identity");
    if (serializeDestination && destinationId.empty()) {
        throw std::invalid_argument("Serialized destination requires a physical destination identity");
    }
    if (!task) throw std::invalid_argument("Scheduled import requires a task");
    auto completion = std::make_shared<std::promise<void>>();
    auto future = completion->get_future();
    {
        std::lock_guard lock(mutex_);
        if (stopping_) throw std::runtime_error("Import scheduler is stopped");
        queue_.push_back({std::move(deviceId), std::move(destinationId),
            serializeDestination, std::move(task), completion});
    }
    condition_.notify_all();
    return future;
}

void ImportScheduler::shutdown() {
    std::deque<Entry> cancelled;
    {
        std::lock_guard lock(mutex_);
        if (stopping_) return;
        stopping_ = true;
        cancelled.swap(queue_);
        for (auto& worker : workers_) worker.request_stop();
    }
    for (auto& entry : cancelled) {
        try {
            throw std::runtime_error("Import task cancelled during scheduler shutdown");
        } catch (...) {
            entry.completion->set_exception(std::current_exception());
        }
    }
    condition_.notify_all();
    workers_.clear();
}

std::size_t ImportScheduler::workerCount() const noexcept {
    return workerCount_;
}

void ImportScheduler::run(const std::stop_token stopToken) {
    while (!stopToken.stop_requested()) {
        Entry entry;
        {
            std::unique_lock lock(mutex_);
            condition_.wait(lock, [&] {
                return stopping_ || stopToken.stop_requested() ||
                    std::ranges::any_of(queue_, [&](const Entry& candidate) {
                        return !activeDevices_.contains(candidate.deviceId) &&
                            (!candidate.serializeDestination ||
                             !activeDestinations_.contains(candidate.destinationId));
                    });
            });
            if (stopping_ || stopToken.stop_requested()) return;
            const auto found = std::ranges::find_if(queue_, [&](const Entry& candidate) {
                return !activeDevices_.contains(candidate.deviceId) &&
                    (!candidate.serializeDestination ||
                     !activeDestinations_.contains(candidate.destinationId));
            });
            if (found == queue_.end()) continue;
            entry = std::move(*found);
            queue_.erase(found);
            activeDevices_.insert(entry.deviceId);
            if (entry.serializeDestination) activeDestinations_.insert(entry.destinationId);
        }

        try {
            entry.task(stopToken);
            entry.completion->set_value();
        } catch (...) {
            entry.completion->set_exception(std::current_exception());
        }
        {
            std::lock_guard lock(mutex_);
            activeDevices_.erase(entry.deviceId);
            if (entry.serializeDestination) activeDestinations_.erase(entry.destinationId);
        }
        condition_.notify_all();
    }
}

} // namespace cardingest
