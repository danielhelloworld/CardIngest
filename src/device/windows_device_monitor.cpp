#include "cardingest/device/windows_device_monitor.hpp"

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <dbt.h>

#include <stdexcept>
#include <utility>

namespace cardingest {
namespace {

constexpr wchar_t windowClassName[] = L"CardIngest.DeviceMonitor.Window";

LRESULT CALLBACK monitorWindowProcedure(
    HWND window,
    UINT message,
    WPARAM wordParameter,
    LPARAM longParameter) {
    return static_cast<LRESULT>(WindowsDeviceMonitor::windowProcedure(
        window,
        message,
        static_cast<std::uintptr_t>(wordParameter),
        static_cast<std::intptr_t>(longParameter)));
}

std::vector<std::filesystem::path> volumeRoots(const DWORD unitMask) {
    std::vector<std::filesystem::path> result;
    for (unsigned int index = 0; index < 26; ++index) {
        if ((unitMask & (1UL << index)) == 0) continue;
        std::wstring root{static_cast<wchar_t>(L'A' + index), L':', L'\\'};
        result.emplace_back(root);
    }
    return result;
}

} // namespace

WindowsDeviceMonitor::WindowsDeviceMonitor(std::shared_ptr<const WindowsVolumeInspector> inspector)
    : inspector_(std::move(inspector)) {
    if (!inspector_) throw std::invalid_argument("Device monitor requires a volume inspector");
}

WindowsDeviceMonitor::~WindowsDeviceMonitor() {
    stop();
}

std::vector<VolumeInfo> WindowsDeviceMonitor::enumerate() const {
    return inspector_->enumerateMountedVolumes();
}

void WindowsDeviceMonitor::setEventHandler(EventHandler handler) {
    std::lock_guard lock(mutex_);
    eventHandler_ = std::move(handler);
}

void WindowsDeviceMonitor::start() {
    std::unique_lock lock(mutex_);
    if (thread_.joinable()) return;
    ready_ = false;
    startupError_.clear();
    thread_ = std::jthread([this](const std::stop_token token) { run(token); });
    readyCondition_.wait(lock, [this] { return ready_ || !startupError_.empty(); });
    if (!startupError_.empty()) {
        const auto message = startupError_;
        lock.unlock();
        stop();
        throw std::runtime_error(message);
    }
}

void WindowsDeviceMonitor::stop() {
    std::jthread thread;
    {
        std::lock_guard lock(mutex_);
        if (!thread_.joinable()) return;
        thread_.request_stop();
        if (window_) PostMessageW(static_cast<HWND>(window_), WM_CLOSE, 0, 0);
        else if (threadId_ != 0) PostThreadMessageW(threadId_, WM_QUIT, 0, 0);
        thread = std::move(thread_);
    }
    if (thread.joinable()) thread.join();
}

void WindowsDeviceMonitor::run(const std::stop_token stopToken) {
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSW windowClass{};
    windowClass.lpfnWndProc = monitorWindowProcedure;
    windowClass.hInstance = instance;
    windowClass.lpszClassName = windowClassName;
    const ATOM atom = RegisterClassW(&windowClass);
    if (atom == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        std::lock_guard lock(mutex_);
        startupError_ = "Unable to register Windows device-monitor window class";
        readyCondition_.notify_all();
        return;
    }

    const HWND window = CreateWindowExW(0, windowClassName, L"CardIngest Device Monitor",
        WS_OVERLAPPED, 0, 0, 0, 0, nullptr, nullptr, instance, this);
    if (!window) {
        std::lock_guard lock(mutex_);
        startupError_ = "Unable to create Windows device-monitor window";
        readyCondition_.notify_all();
        return;
    }
    {
        std::lock_guard lock(mutex_);
        window_ = window;
        threadId_ = GetCurrentThreadId();
        ready_ = true;
        for (const auto& volume : inspector_->enumerateMountedVolumes()) {
            knownVolumes_[volume.rootPath.wstring()] = volume;
        }
        readyCondition_.notify_all();
    }

    MSG message{};
    while (!stopToken.stop_requested()) {
        const BOOL result = GetMessageW(&message, nullptr, 0, 0);
        if (result <= 0) break;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (IsWindow(window)) DestroyWindow(window);
    {
        std::lock_guard lock(mutex_);
        window_ = nullptr;
        threadId_ = 0;
        ready_ = false;
    }
}

void WindowsDeviceMonitor::handleDeviceChange(
    const std::uintptr_t eventCode,
    const std::intptr_t eventData) {
    if (eventCode == DBT_DEVNODES_CHANGED) {
        publish({DeviceEventType::TopologyChanged, {}});
        return;
    }
    if (eventData == 0) return;
    const auto* header = reinterpret_cast<const DEV_BROADCAST_HDR*>(eventData);
    if (header->dbch_devicetype != DBT_DEVTYP_VOLUME) return;
    const auto* volumeEvent = reinterpret_cast<const DEV_BROADCAST_VOLUME*>(header);

    DeviceEventType type;
    if (eventCode == DBT_DEVICEARRIVAL) type = DeviceEventType::Arrived;
    else if (eventCode == DBT_DEVICEQUERYREMOVE || eventCode == DBT_DEVICEREMOVEPENDING) {
        type = DeviceEventType::RemovalPending;
    } else if (eventCode == DBT_DEVICEREMOVECOMPLETE) type = DeviceEventType::Removed;
    else return;

    for (const auto& root : volumeRoots(volumeEvent->dbcv_unitmask)) {
        DeviceEvent event;
        event.type = type;
        if (type == DeviceEventType::Arrived) {
            if (auto inspected = inspector_->inspect(root)) {
                event.volume = *inspected;
                std::lock_guard lock(mutex_);
                knownVolumes_[root.wstring()] = *inspected;
            } else {
                event.volume.rootPath = root;
            }
        } else {
            std::lock_guard lock(mutex_);
            const auto found = knownVolumes_.find(root.wstring());
            if (found != knownVolumes_.end()) event.volume = found->second;
            else event.volume.rootPath = root;
            if (type == DeviceEventType::Removed) knownVolumes_.erase(root.wstring());
        }
        publish(std::move(event));
    }
}

void WindowsDeviceMonitor::publish(DeviceEvent event) {
    EventHandler handler;
    {
        std::lock_guard lock(mutex_);
        handler = eventHandler_;
    }
    if (handler) handler(event);
}

std::intptr_t WindowsDeviceMonitor::windowProcedure(
    void* rawWindow,
    const unsigned int message,
    const std::uintptr_t wordParameter,
    const std::intptr_t longParameter) {
    const auto window = static_cast<HWND>(rawWindow);
    WindowsDeviceMonitor* monitor = reinterpret_cast<WindowsDeviceMonitor*>(
        GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(longParameter);
        monitor = static_cast<WindowsDeviceMonitor*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(monitor));
    }
    if (message == WM_DEVICECHANGE && monitor) {
        monitor->handleDeviceChange(wordParameter, longParameter);
        return TRUE;
    }
    if (message == WM_CLOSE) {
        DestroyWindow(window);
        return 0;
    }
    if (message == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return static_cast<std::intptr_t>(DefWindowProcW(window, message,
        static_cast<WPARAM>(wordParameter), static_cast<LPARAM>(longParameter)));
}

} // namespace cardingest
