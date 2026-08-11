#pragma once

#include "cardingest/device/windows_volume_inspector.hpp"

#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <thread>

namespace cardingest {

class WindowsDeviceMonitor final : public IDeviceMonitor {
public:
    explicit WindowsDeviceMonitor(
        std::shared_ptr<const WindowsVolumeInspector> inspector =
            std::make_shared<WindowsVolumeInspector>());
    ~WindowsDeviceMonitor() override;

    WindowsDeviceMonitor(const WindowsDeviceMonitor&) = delete;
    WindowsDeviceMonitor& operator=(const WindowsDeviceMonitor&) = delete;

    std::vector<VolumeInfo> enumerate() const override;
    void setEventHandler(EventHandler handler) override;
    void start() override;
    void stop() override;

    static std::intptr_t windowProcedure(
        void* window,
        unsigned int message,
        std::uintptr_t wordParameter,
        std::intptr_t longParameter);

private:
    void run(std::stop_token stopToken);
    void handleDeviceChange(std::uintptr_t eventCode, std::intptr_t eventData);
    void publish(DeviceEvent event);

    std::shared_ptr<const WindowsVolumeInspector> inspector_;
    mutable std::mutex mutex_;
    EventHandler eventHandler_;
    std::map<std::wstring, VolumeInfo> knownVolumes_;
    std::jthread thread_;
    std::condition_variable readyCondition_;
    bool ready_{false};
    std::string startupError_;
    unsigned long threadId_{0};
    void* window_{nullptr};
};

} // namespace cardingest
