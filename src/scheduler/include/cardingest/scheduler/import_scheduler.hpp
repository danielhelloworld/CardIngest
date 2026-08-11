#pragma once

#include <condition_variable>
#include <deque>
#include <functional>
#include <future>
#include <mutex>
#include <set>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace cardingest {

// Bounded worker scheduler. Jobs from one physical source are serialized. A
// destination may also be serialized for rotational media; SSD/NVMe callers
// can opt out while retaining the global worker bound.
class ImportScheduler {
public:
    using Task = std::function<void(std::stop_token)>;

    explicit ImportScheduler(std::size_t workerCount = 0);
    ~ImportScheduler();

    ImportScheduler(const ImportScheduler&) = delete;
    ImportScheduler& operator=(const ImportScheduler&) = delete;

    std::future<void> submit(std::string deviceId, Task task);
    std::future<void> submit(
        std::string deviceId,
        std::string destinationId,
        bool serializeDestination,
        Task task);
    void shutdown();
    [[nodiscard]] std::size_t workerCount() const noexcept;

private:
    struct Entry {
        std::string deviceId;
        std::string destinationId;
        bool serializeDestination{false};
        Task task;
        std::shared_ptr<std::promise<void>> completion;
    };

    void run(std::stop_token stopToken);

    std::size_t workerCount_{0};
    mutable std::mutex mutex_;
    std::condition_variable condition_;
    std::deque<Entry> queue_;
    std::set<std::string> activeDevices_;
    std::set<std::string> activeDestinations_;
    bool stopping_{false};
    std::vector<std::jthread> workers_;
};

} // namespace cardingest
