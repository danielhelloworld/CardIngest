#include "cardingest/device/windows_device_monitor.hpp"
#include "cardingest/application/import_service.hpp"
#include "cardingest/catalog/sqlite_catalog.hpp"
#include "cardingest/classifier/device_classifier.hpp"
#include "cardingest/metadata/windows_shell_metadata_provider.hpp"
#include "cardingest/scanner/media_scanner.hpp"
#include "cardingest/transfer/safe_transfer_engine.hpp"
#include "cardingest/processing/processing_pipeline.hpp"

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <windowsx.h>
#include <d2d1.h>
#include <dwrite.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <format>
#include <functional>
#include <mutex>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {

bool lightTheme = false;

struct SourceStats {
    std::size_t photos{0};
    std::size_t videos{0};
    std::size_t audio{0};
    std::size_t sidecars{0};
    std::uint64_t bytes{0};
};

enum class ImportScope { All, SelectedDirectories };
enum class ProcessingScope { AllImportedVideos, SelectedDirectories, SelectedFiles };

D2D1_COLOR_F color(const UINT32 rgb, const float alpha = 1.0F) {
    if (!lightTheme) return D2D1::ColorF(rgb, alpha);
    UINT32 mapped = rgb;
    switch (rgb) {
    case 0x39D9C4: mapped = 0x0B887C; break;
    case 0x63DCCA:
    case 0x6BE4D3:
    case 0x9BEDE1: mapped = 0x08786F; break;
    case 0x07100F: mapped = 0xFFFFFF; break;
    case 0x0A0F16: mapped = 0xF3F6F8; break;
    case 0x101923:
    case 0x111A24: mapped = 0xFFFFFF; break;
    case 0x18232D:
    case 0x1A2731:
    case 0x1C2934:
    case 0x203039:
    case 0x20313A: mapped = 0xE5EBEF; break;
    case 0x18332F:
    case 0x16312E:
    case 0x132A27: mapped = 0xD8F2ED; break;
    case 0xF1F6FA:
    case 0xF2F7FA:
    case 0xEEF4F8:
    case 0xEAF0F4:
    case 0xEDF4F7:
    case 0xE9FFFB:
    case 0xDCE6EC: mapped = 0x18232D; break;
    case 0x93A2B1:
    case 0x91A2B1:
    case 0x8798A8:
    case 0x7E91A4:
    case 0x788A9B:
    case 0x718495:
    case 0x708292: mapped = 0x596B78; break;
    default: break;
    }
    return D2D1::ColorF(mapped, alpha);
}

std::wstring wide(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
        static_cast<int>(utf8.size()), nullptr, 0);
    if (length <= 0) return {};
    std::wstring result(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
        static_cast<int>(utf8.size()), result.data(), length);
    return result;
}

std::string utf8Path(const std::filesystem::path& path) {
    const auto value = path.generic_u8string();
    return {value.begin(), value.end()};
}

std::wstring capacity(const std::uint64_t bytes) {
    constexpr double gib = 1024.0 * 1024.0 * 1024.0;
    return std::format(L"{:.1f} GB", static_cast<double>(bytes) / gib);
}

std::wstring dataSize(const std::uint64_t bytes) {
    constexpr double kib = 1024.0;
    constexpr double mib = kib * 1024.0;
    constexpr double gib = mib * 1024.0;
    if (bytes >= static_cast<std::uint64_t>(gib)) {
        return std::format(L"{:.1f} GB", static_cast<double>(bytes) / gib);
    }
    if (bytes >= static_cast<std::uint64_t>(mib)) {
        return std::format(L"{:.1f} MB", static_cast<double>(bytes) / mib);
    }
    if (bytes >= static_cast<std::uint64_t>(kib)) {
        return std::format(L"{:.1f} KB", static_cast<double>(bytes) / kib);
    }
    return std::format(L"{} B", bytes);
}

std::wstring durationLabel(const double seconds) {
    const auto rounded = static_cast<std::uint64_t>(seconds > 0.0 ? seconds : 0.0);
    if (rounded >= 3600) return std::format(L"{}:{:02}:{:02}", rounded / 3600,
        (rounded / 60) % 60, rounded % 60);
    return std::format(L"{}:{:02}", rounded / 60, rounded % 60);
}

class App {
public:
    bool initialize(
        const HINSTANCE instance,
        std::filesystem::path initialDestination = {},
        const std::size_t initialPage = 0) {
        destination_ = std::move(initialDestination);
        currentPage_ = initialPage;
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, factory_.GetAddressOf()))) return false;
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                reinterpret_cast<IUnknown**>(writeFactory_.GetAddressOf())))) return false;
        createTextFormat(32.0F, DWRITE_FONT_WEIGHT_SEMI_BOLD, titleFormat_);
        createTextFormat(20.0F, DWRITE_FONT_WEIGHT_SEMI_BOLD, headingFormat_);
        createTextFormat(14.0F, DWRITE_FONT_WEIGHT_NORMAL, bodyFormat_);
        createTextFormat(12.0F, DWRITE_FONT_WEIGHT_NORMAL, smallFormat_);
        createTextFormat(13.0F, DWRITE_FONT_WEIGHT_SEMI_BOLD, buttonFormat_);

        WNDCLASSEXW windowClass{sizeof(windowClass)};
        windowClass.lpfnWndProc = windowProcedure;
        windowClass.hInstance = instance;
        windowClass.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
        windowClass.lpszClassName = L"CardIngest.MainWindow";
        windowClass.hbrBackground = nullptr;
        if (!RegisterClassExW(&windowClass) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

        window_ = CreateWindowExW(0, windowClass.lpszClassName, L"CardIngest — 可靠拷卡工作台",
            WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT, 1320, 820,
            nullptr, nullptr, instance, this);
        if (!window_) return false;
        monitor_.setEventHandler([this](const cardingest::DeviceEvent&) {
            PostMessageW(window_, WM_APP + 1, 0, 0);
        });
        refreshDevices();
        monitor_.start();
        if (!destination_.empty()) {
            loadHistory();
            loadProjects();
        }
        ShowWindow(window_, SW_SHOWMAXIMIZED);
        RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ALLCHILDREN);
        return true;
    }

    int run() {
        MSG message{};
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        return static_cast<int>(message.wParam);
    }

private:
    static LRESULT CALLBACK windowProcedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
        App* app = reinterpret_cast<App*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        if (message == WM_NCCREATE) {
            const auto* create = reinterpret_cast<CREATESTRUCTW*>(lparam);
            app = static_cast<App*>(create->lpCreateParams);
            SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
        }
        if (!app) return DefWindowProcW(window, message, wparam, lparam);
        switch (message) {
        case WM_PAINT: app->paint(); return 0;
        case WM_SIZE: app->resize(LOWORD(lparam), HIWORD(lparam)); return 0;
        case WM_DPICHANGED: {
            const auto* suggested = reinterpret_cast<const RECT*>(lparam);
            SetWindowPos(window, nullptr, suggested->left, suggested->top,
                suggested->right - suggested->left, suggested->bottom - suggested->top,
                SWP_NOACTIVATE | SWP_NOZORDER);
            if (app->target_) {
                const float dpi = static_cast<float>(HIWORD(wparam));
                app->target_->SetDpi(dpi, dpi);
            }
            InvalidateRect(window, nullptr, FALSE);
            return 0;
        }
        case WM_LBUTTONDOWN: app->pointerDown(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)); return 0;
        case WM_LBUTTONUP: app->pointerUp(GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)); return 0;
        case WM_CAPTURECHANGED: app->cancelPointerFeedback(); return 0;
        case WM_TIMER: app->finishClickFeedback(static_cast<UINT_PTR>(wparam)); return 0;
        case WM_APP + 1: app->refreshDevices(); return 0;
        case WM_APP + 2: InvalidateRect(window, nullptr, FALSE); return 0;
        case WM_APP + 3: app->loadHistory(); InvalidateRect(window, nullptr, FALSE); return 0;
        case WM_APP + 4: app->loadProcessingJobs(); InvalidateRect(window, nullptr, FALSE); return 0;
        case WM_DESTROY:
            app->importThread_.request_stop();
            app->importThread_ = std::jthread{};
            app->probeThread_.request_stop();
            app->probeThread_ = std::jthread{};
            app->processingThread_.request_stop();
            app->processingThread_ = std::jthread{};
            app->monitor_.stop();
            PostQuitMessage(0);
            return 0;
        default: return DefWindowProcW(window, message, wparam, lparam);
        }
    }

    void createTextFormat(float size, DWRITE_FONT_WEIGHT weight, ComPtr<IDWriteTextFormat>& target) {
        writeFactory_->CreateTextFormat(L"Segoe UI Variable Text", nullptr, weight,
            DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN", &target);
        target->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    }

    void ensureTarget() {
        if (target_) return;
        RECT rect{};
        GetClientRect(window_, &rect);
        factory_->CreateHwndRenderTarget(D2D1::RenderTargetProperties(),
            D2D1::HwndRenderTargetProperties(window_, D2D1::SizeU(rect.right, rect.bottom)), &target_);
        const float dpi = static_cast<float>(GetDpiForWindow(window_));
        target_->SetDpi(dpi, dpi);
    }

    void refreshDevices() {
        std::string selectedId;
        if (selected_ < devices_.size()) selectedId = devices_[selected_].stableId;
        devices_ = monitor_.enumerate();
        for (const auto& manual : manualDevices_) {
            const auto duplicate = std::ranges::find_if(devices_, [&](const auto& device) {
                return device.rootPath.lexically_normal() == manual.rootPath.lexically_normal();
            });
            if (duplicate == devices_.end()) devices_.push_back(manual);
        }
        std::ranges::stable_sort(devices_, std::greater{}, [](const auto& device) {
            return device.removable;
        });
        selected_ = noSelection;
        if (!selectedId.empty()) {
            const auto existing = std::ranges::find_if(devices_, [&](const auto& device) {
                return device.stableId == selectedId && device.removable;
            });
            if (existing != devices_.end()) selected_ = static_cast<std::size_t>(existing - devices_.begin());
        }
        if (selected_ == noSelection) {
            const auto removable = std::ranges::find_if(devices_, [](const auto& device) {
                return device.removable;
            });
            if (removable != devices_.end()) selected_ = static_cast<std::size_t>(removable - devices_.begin());
        }
        startProbe();
        InvalidateRect(window_, nullptr, FALSE);
    }

    static std::wstring categoryLabel(const cardingest::DeviceCategory category) {
        switch (category) {
        case cardingest::DeviceCategory::Camera: return L"相机";
        case cardingest::DeviceCategory::ActionCamera: return L"运动相机";
        case cardingest::DeviceCategory::Drone: return L"无人机";
        case cardingest::DeviceCategory::AudioRecorder: return L"录音设备";
        case cardingest::DeviceCategory::GenericMedia: return L"通用媒体卡";
        case cardingest::DeviceCategory::Unknown: return L"正在识别";
        }
        return L"正在识别";
    }

    ComPtr<ID2D1SolidColorBrush> brush(const D2D1_COLOR_F value) {
        ComPtr<ID2D1SolidColorBrush> result;
        target_->CreateSolidColorBrush(value, &result);
        return result;
    }

    void text(const std::wstring& content, const D2D1_RECT_F rect, IDWriteTextFormat* format,
        const D2D1_COLOR_F tint) {
        const auto fill = brush(tint);
        target_->DrawText(content.c_str(), static_cast<UINT32>(content.size()), format, rect, fill.Get(),
            D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }

    void rounded(const D2D1_RECT_F rect, const float radius, const D2D1_COLOR_F value) {
        const auto fill = brush(value);
        target_->FillRoundedRectangle(D2D1::RoundedRect(rect, radius, radius), fill.Get());
    }

    void paint() {
        PAINTSTRUCT paint{};
        BeginPaint(window_, &paint);
        ensureTarget();
        target_->BeginDraw();
        target_->Clear(color(0x0A0F16));
        const auto size = target_->GetSize();
        bool importing = false;
        cardingest::ImportEvent importEvent;
        std::wstring importStatus;
        std::shared_ptr<const cardingest::ImportPreview> preview;
        {
            std::lock_guard lock(importMutex_);
            importing = importing_;
            importEvent = importEvent_;
            importStatus = importStatus_;
            preview = preview_;
        }

        rounded(D2D1::RectF(18, 18, 244, size.height - 18), 22, color(0x101923));
        rounded(D2D1::RectF(38, 38, 78, 78), 12, color(0x39D9C4));
        text(L"C", D2D1::RectF(50, 43, 72, 75), headingFormat_.Get(), color(0x07100F));
        text(L"CardIngest", D2D1::RectF(90, 39, 220, 66), headingFormat_.Get(), color(0xF1F6FA));
        text(L"可靠拷卡工作台", D2D1::RectF(90, 65, 225, 88), smallFormat_.Get(), color(0x7E91A4));

        const std::vector<std::wstring> nav{
            L"设备与导入", L"导入历史", L"目录规则", L"校验中心", L"设置", L"项目管理", L"处理队列"};
        navRects_.clear();
        for (std::size_t index = 0; index < nav.size(); ++index) {
            const float top = 125.0F + static_cast<float>(index) * 52.0F;
            navRects_.push_back(D2D1::RectF(30, top, 232, top + 40));
            if (index == currentPage_) rounded(navRects_.back(), 11, color(0x18332F));
            rounded(D2D1::RectF(48, top + 13, 58, top + 23), 3,
                index == currentPage_ ? color(0x39D9C4) : color(0x526170));
            text(nav[index], D2D1::RectF(73, top + 9, 220, top + 34), bodyFormat_.Get(),
                index == currentPage_ ? color(0xE9FFFB) : color(0x93A2B1));
        }
        text(L"CORE  0.1.0", D2D1::RectF(42, size.height - 62, 200, size.height - 40),
            smallFormat_.Get(), color(0x526170));

        const float left = 278.0F;
        text(L"设备与导入", D2D1::RectF(left, 35, 600, 78), titleFormat_.Get(), color(0xF2F7FA));
        text(L"插入存储卡后自动识别、分类并进行可验证导入", D2D1::RectF(left, 82, 760, 110),
            bodyFormat_.Get(), color(0x8798A8));
        rounded(D2D1::RectF(size.width - 176, 44, size.width - 30, 78), 17, color(0x132A27));
        rounded(D2D1::RectF(size.width - 157, 56, size.width - 149, 64), 4, color(0x39D9C4));
        text(L"设备监听中", D2D1::RectF(size.width - 140, 51, size.width - 43, 73),
            smallFormat_.Get(), color(0x9BEDE1));

        const float cardTop = 132.0F;
        const float gap = 14.0F;
        const float cardWidth = (size.width - left - 30 - gap * 2) / 3.0F;
        const std::vector<std::pair<std::wstring, std::wstring>> metrics{
            {std::to_wstring(devices_.size()), L"已挂载设备"},
            {std::to_wstring(std::ranges::count_if(devices_, [](const auto& item) { return item.removable; })), L"可移动介质"},
            {L"BLAKE3", L"默认完整校验"}};
        for (std::size_t index = 0; index < metrics.size(); ++index) {
            const float x = left + static_cast<float>(index) * (cardWidth + gap);
            rounded(D2D1::RectF(x, cardTop, x + cardWidth, cardTop + 92), 16, color(0x111A24));
            text(metrics[index].first, D2D1::RectF(x + 18, cardTop + 15, x + cardWidth - 12, cardTop + 50),
                headingFormat_.Get(), index == 2 ? color(0x39D9C4) : color(0xEEF4F8));
            text(metrics[index].second, D2D1::RectF(x + 18, cardTop + 56, x + cardWidth - 12, cardTop + 78),
                smallFormat_.Get(), color(0x788A9B));
        }

        text(L"可用设备", D2D1::RectF(left, 254, 500, 284), headingFormat_.Get(), color(0xEAF0F4));
        addDeviceRect_ = D2D1::RectF(size.width - 242, 250, size.width - 133, 282);
        rounded(addDeviceRect_, 10, color(0x18332F));
        text(L"＋ 加入设备", D2D1::RectF(size.width - 226, 257, size.width - 143, 277),
            smallFormat_.Get(), color(0x9BEDE1));
        rounded(D2D1::RectF(size.width - 123, 250, size.width - 30, 282), 10, color(0x18232D));
        text(L"刷新设备", D2D1::RectF(size.width - 105, 257, size.width - 42, 277),
            smallFormat_.Get(), color(0xA8B8C5));
        refreshRect_ = D2D1::RectF(size.width - 123, 250, size.width - 30, 282);

        deviceRects_.clear();
        correctionRects_.clear();
        float y = 298.0F;
        const float actionY = size.height - 156;
        const auto availableRows = actionY > y ? static_cast<std::size_t>((actionY - y) / 98.0F) : 0;
        const std::size_t shown = (std::min)(devices_.size(), availableRows);
        for (std::size_t index = 0; index < shown; ++index) {
            const auto rect = D2D1::RectF(left, y, size.width - 30, y + 86);
            deviceRects_.push_back(rect);
            rounded(rect, 15, index == selected_ ? color(0x16312E) : color(0x111A24));
            rounded(D2D1::RectF(left + 16, y + 17, left + 68, y + 69), 13,
                index == selected_ ? color(0x39D9C4) : color(0x1C2934));
            text(devices_[index].removable ? L"SD" : L"HD", D2D1::RectF(left + 29, y + 32, left + 62, y + 55),
                buttonFormat_.Get(), index == selected_ ? color(0x07100F) : color(0x95A7B5));
            const auto name = devices_[index].label.empty() ? devices_[index].rootPath.wstring() : wide(devices_[index].label);
            text(name, D2D1::RectF(left + 84, y + 14, size.width - 330, y + 41),
                bodyFormat_.Get(), color(0xEEF4F8));
            auto details = wide(devices_[index].busType) + L"  ·  " + wide(devices_[index].fileSystem) +
                L"  ·  " + capacity(devices_[index].capacityBytes);
            {
                std::lock_guard lock(importMutex_);
                if (const auto stats = sourceStats_.find(devices_[index].stableId); stats != sourceStats_.end()) {
                    details += std::format(L"  ·  照片 {}  视频 {}  音频 {}  ·  {}",
                        stats->second.photos, stats->second.videos, stats->second.audio,
                        dataSize(stats->second.bytes));
                }
            }
            text(details, D2D1::RectF(left + 84, y + 46, size.width - 260, y + 68),
                smallFormat_.Get(), color(0x718495));
            std::wstring state = devices_[index].removable ? L"正在识别" : L"本机磁盘";
            if (devices_[index].removable) {
                std::lock_guard lock(importMutex_);
                if (const auto found = classifications_.find(devices_[index].stableId);
                    found != classifications_.end()) {
                    state = categoryLabel(found->second.category) + std::format(L"  {:.0f}%",
                        found->second.confidence * 100.0);
                    const auto model = found->second.model.empty() ? found->second.manufacturer : found->second.model;
                    if (!model.empty()) {
                        text(wide(model), D2D1::RectF(size.width - 315, y + 15, size.width - 152, y + 39),
                            smallFormat_.Get(), color(0x91A2B1));
                    }
                }
            }
            text(state, D2D1::RectF(size.width - 146, y + 42, size.width - 48, y + 65),
                smallFormat_.Get(), devices_[index].removable ? color(0x6BE4D3) : color(0x708292));
            if (devices_[index].removable) {
                const auto correction = D2D1::RectF(size.width - 224, y + 38, size.width - 158, y + 67);
                correctionRects_.push_back(correction);
                rounded(correction, 9, color(0x1A2731));
                text(L"修正", D2D1::RectF(size.width - 208, y + 44, size.width - 168, y + 63),
                    smallFormat_.Get(), color(0x9BEDE1));
            } else {
                correctionRects_.push_back(D2D1::RectF());
            }
            y += 98.0F;
        }
        if (shown == 0) {
            rounded(D2D1::RectF(left, y, size.width - 30, y + 100), 15, color(0x111A24));
            text(L"尚未发现可用设备", D2D1::RectF(left + 24, y + 25, size.width - 60, y + 52),
                bodyFormat_.Get(), color(0x91A2B1));
        }

        rounded(D2D1::RectF(left, actionY, size.width - 30, actionY + 122), 17, color(0x111A24));
        const auto primaryStatus = importing ?
            (importEvent.relativePath.empty() ? importStatus : importEvent.relativePath.wstring()) :
            (destination_.empty() ? L"尚未选择目标资料库" : destination_.wstring());
        text(primaryStatus,
            D2D1::RectF(left + 20, actionY + 18, size.width - 470, actionY + 43),
            bodyFormat_.Get(), destination_.empty() ? color(0x718495) : color(0xDCE6EC));
        const auto scopeLabel = importScope_ == ImportScope::All ? L"全部内容" :
            std::format(L"{} 个目录", includedDirectories_.size());
        const auto projectLabel = projectName_.empty() ? L"资料库模式" : L"项目：" + wide(projectName_);
        auto secondaryStatus = !importStatus.empty() ? importStatus : projectLabel + L"  ·  " + scopeLabel;
        if (importing && importEvent.bytesPerSecond > 0.0) {
            secondaryStatus = std::format(L"{}  ·  当前 {:.1f} / 平均 {:.1f} MB/s  ·  剩余 {}",
                importStatus, importEvent.bytesPerSecond / (1024.0 * 1024.0),
                importEvent.averageBytesPerSecond / (1024.0 * 1024.0),
                durationLabel(importEvent.etaSeconds));
        }
        text(secondaryStatus, D2D1::RectF(left + 20, actionY + 48, size.width - 470, actionY + 68),
            smallFormat_.Get(), color(0x536676));
        if (importing && importEvent.total > 0) {
            const float ratio = std::clamp(static_cast<float>(importEvent.completed) /
                static_cast<float>(importEvent.total), 0.0F, 1.0F);
            rounded(D2D1::RectF(left + 20, actionY + 70, size.width - 470, actionY + 74), 2, color(0x20313A));
            rounded(D2D1::RectF(left + 20, actionY + 70,
                left + 20 + (size.width - left - 490) * ratio, actionY + 74), 2, color(0x39D9C4));
            if (importEvent.fileTotal > 0) {
                const float fileRatio = std::clamp(static_cast<float>(importEvent.fileCompleted) /
                    static_cast<float>(importEvent.fileTotal), 0.0F, 1.0F);
                rounded(D2D1::RectF(left + 20, actionY + 64, size.width - 470, actionY + 67), 2, color(0x20313A));
                rounded(D2D1::RectF(left + 20, actionY + 64,
                    left + 20 + (size.width - left - 490) * fileRatio, actionY + 67), 2, color(0x6A8FA9));
            }
        }
        projectRect_ = D2D1::RectF(size.width - 430, actionY + 14, size.width - 270, actionY + 52);
        rounded(projectRect_, 11, projectName_.empty() ? color(0x1A2731) : color(0x18332F));
        text(projectName_.empty() ? L"新建 / 选择项目" : L"项目：" + wide(projectName_),
            D2D1::RectF(size.width - 414, actionY + 24, size.width - 282, actionY + 46),
            smallFormat_.Get(), projectName_.empty() ? color(0xB7C6D1) : color(0x9BEDE1));
        allScopeRect_ = D2D1::RectF(size.width - 258, actionY + 14, size.width - 170, actionY + 52);
        partialScopeRect_ = D2D1::RectF(size.width - 158, actionY + 14, size.width - 46, actionY + 52);
        rounded(allScopeRect_, 11, importScope_ == ImportScope::All ? color(0x18332F) : color(0x1A2731));
        rounded(partialScopeRect_, 11,
            importScope_ == ImportScope::SelectedDirectories ? color(0x18332F) : color(0x1A2731));
        text(L"全部导入", D2D1::RectF(size.width - 242, actionY + 24, size.width - 180, actionY + 46),
            smallFormat_.Get(), importScope_ == ImportScope::All ? color(0x9BEDE1) : color(0xA8B8C5));
        text(importScope_ == ImportScope::SelectedDirectories ?
                std::format(L"部分目录 {}", includedDirectories_.size()) : L"部分目录",
            D2D1::RectF(size.width - 144, actionY + 24, size.width - 56, actionY + 46),
            smallFormat_.Get(), importScope_ == ImportScope::SelectedDirectories ?
                color(0x9BEDE1) : color(0xA8B8C5));

        destinationRect_ = D2D1::RectF(size.width - 338, actionY + 66, size.width - 188, actionY + 110);
        rounded(destinationRect_, 12, color(0x1A2731));
        const bool paused = importing && importControl_ && importControl_->paused();
        text(importing ? (paused ? L"继续" : L"暂停") : L"选择目标目录",
            D2D1::RectF(size.width - 310, actionY + 78, size.width - 205, actionY + 101),
            buttonFormat_.Get(), color(0xB7C6D1));
        importRect_ = D2D1::RectF(size.width - 174, actionY + 66, size.width - 46, actionY + 110);
        const bool canImport = selected_ != noSelection && !destination_.empty() && !importing;
        rounded(importRect_, 12, canImport ? color(0x39D9C4) : color(0x203039));
        text(importing ? L"取消" : (preview ? L"开始导入" : L"分析导入"),
            D2D1::RectF(size.width - 148, actionY + 78, size.width - 62, actionY + 101),
            buttonFormat_.Get(), canImport ? color(0x07100F) : (importing ? color(0xE08C8C) : color(0x647683)));

        proxyToggleRect_ = gyroflowToggleRect_ = processAllRect_ =
            processDirectoriesRect_ = processFilesRect_ = D2D1::RectF();
        if (preview && !importing) drawPlanPreview(size, left, actionY, *preview);

        if (currentPage_ == 1) drawHistory(size, left);
        else if (currentPage_ == 2) drawDirectoryRules(size, left);
        else if (currentPage_ == 3) drawVerification(size, left);
        else if (currentPage_ == 4) drawSettings(size, left);
        else if (currentPage_ == 5) drawProjects(size, left);
        else if (currentPage_ == 6) drawProcessingQueue(size, left);

        drawPointerFeedback();

        const HRESULT result = target_->EndDraw();
        if (result == D2DERR_RECREATE_TARGET) target_.Reset();
        EndPaint(window_, &paint);
    }

    void resize(const UINT width, const UINT height) {
        if (target_) target_->Resize(D2D1::SizeU(width, height));
        InvalidateRect(window_, nullptr, FALSE);
    }

    static bool contains(const D2D1_RECT_F rect, const float x, const float y) {
        return x >= rect.left && x <= rect.right && y >= rect.top && y <= rect.bottom;
    }

    std::pair<float, float> toDips(const int pixelX, const int pixelY) const {
        const float scale = 96.0F / static_cast<float>(GetDpiForWindow(window_));
        return {static_cast<float>(pixelX) * scale, static_cast<float>(pixelY) * scale};
    }

    std::optional<D2D1_RECT_F> hitTestInteractive(const float x, const float y) const {
        for (const auto rect : navRects_) if (contains(rect, x, y)) return rect;
        if (currentPage_ == 2) {
            if (contains(namingRect_, x, y)) return namingRect_;
            for (const auto rect : templateRects_) if (contains(rect, x, y)) return rect;
            return std::nullopt;
        }
        if (currentPage_ == 4) {
            if (contains(themeRect_, x, y)) return themeRect_;
            for (const auto rect : verificationModeRects_) if (contains(rect, x, y)) return rect;
            for (const auto rect : timezoneRects_) if (contains(rect, x, y)) return rect;
            return std::nullopt;
        }
        if (currentPage_ == 5) {
            if (contains(projectLibraryRect_, x, y)) return projectLibraryRect_;
            if (contains(newProjectRect_, x, y)) return newProjectRect_;
            if (contains(projectRefreshRect_, x, y)) return projectRefreshRect_;
            if (contains(projectArchivedRect_, x, y)) return projectArchivedRect_;
            for (const auto rect : projectSelectRects_) if (contains(rect, x, y)) return rect;
            for (const auto rect : projectOpenRects_) if (contains(rect, x, y)) return rect;
            for (const auto rect : projectStateRects_) if (contains(rect, x, y)) return rect;
            for (const auto rect : projectSessionLinkRects_) if (contains(rect, x, y)) return rect;
            return std::nullopt;
        }
        if (currentPage_ == 6) {
            if (contains(processingRunRect_, x, y)) return processingRunRect_;
            if (contains(ffmpegPathRect_, x, y)) return ffmpegPathRect_;
            if (contains(gyroflowPathRect_, x, y)) return gyroflowPathRect_;
            if (contains(ffmpegDownloadRect_, x, y)) return ffmpegDownloadRect_;
            if (contains(gyroflowDownloadRect_, x, y)) return gyroflowDownloadRect_;
            for (const auto rect : processingRetryRects_) if (contains(rect, x, y)) return rect;
            return std::nullopt;
        }
        if (currentPage_ != 0) return std::nullopt;
        if (contains(addDeviceRect_, x, y)) return addDeviceRect_;
        if (contains(refreshRect_, x, y)) return refreshRect_;
        for (std::size_t index = 0; index < correctionRects_.size(); ++index) {
            if (index < devices_.size() && devices_[index].removable &&
                contains(correctionRects_[index], x, y)) return correctionRects_[index];
        }
        for (std::size_t index = 0; index < deviceRects_.size(); ++index) {
            if (index < devices_.size() && devices_[index].removable &&
                contains(deviceRects_[index], x, y)) return deviceRects_[index];
        }
        if (contains(projectRect_, x, y)) return projectRect_;
        if (contains(allScopeRect_, x, y)) return allScopeRect_;
        if (contains(partialScopeRect_, x, y)) return partialScopeRect_;
        if (contains(destinationRect_, x, y)) return destinationRect_;
        if (contains(importRect_, x, y)) return importRect_;
        if (contains(proxyToggleRect_, x, y)) return proxyToggleRect_;
        if (contains(gyroflowToggleRect_, x, y)) return gyroflowToggleRect_;
        if (contains(processAllRect_, x, y)) return processAllRect_;
        if (contains(processDirectoriesRect_, x, y)) return processDirectoriesRect_;
        if (contains(processFilesRect_, x, y)) return processFilesRect_;
        return std::nullopt;
    }

    void pointerDown(const int pixelX, const int pixelY) {
        const auto [x, y] = toDips(pixelX, pixelY);
        pressedRect_ = hitTestInteractive(x, y);
        if (!pressedRect_) return;
        pointerPressed_ = true;
        SetCapture(window_);
        RedrawWindow(window_, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    }

    void pointerUp(const int pixelX, const int pixelY) {
        const auto [x, y] = toDips(pixelX, pixelY);
        const bool activate = pointerPressed_ && pressedRect_ && contains(*pressedRect_, x, y);
        if (activate) {
            clickFlashRect_ = pressedRect_;
            SetTimer(window_, clickFeedbackTimerId, 140, nullptr);
        }
        pointerPressed_ = false;
        pressedRect_.reset();
        if (GetCapture() == window_) ReleaseCapture();
        InvalidateRect(window_, nullptr, FALSE);
        if (activate) click(pixelX, pixelY);
    }

    void cancelPointerFeedback() {
        if (!pointerPressed_) return;
        pointerPressed_ = false;
        pressedRect_.reset();
        InvalidateRect(window_, nullptr, FALSE);
    }

    void finishClickFeedback(const UINT_PTR timerId) {
        if (timerId != clickFeedbackTimerId) return;
        KillTimer(window_, clickFeedbackTimerId);
        clickFlashRect_.reset();
        InvalidateRect(window_, nullptr, FALSE);
    }

    void drawPointerFeedback() {
        const auto draw = [&](const D2D1_RECT_F rect, const bool pressed) {
            const float inset = pressed ? 2.0F : 1.0F;
            const auto feedbackRect = D2D1::RectF(rect.left + inset, rect.top + inset,
                rect.right - inset, rect.bottom - inset);
            const auto fill = brush(pressed ? color(0x000000, lightTheme ? 0.10F : 0.22F) :
                color(0x39D9C4, 0.18F));
            target_->FillRoundedRectangle(D2D1::RoundedRect(feedbackRect, 10, 10), fill.Get());
            const auto border = brush(color(0x39D9C4, pressed ? 0.95F : 0.75F));
            target_->DrawRoundedRectangle(D2D1::RoundedRect(feedbackRect, 10, 10),
                border.Get(), pressed ? 2.0F : 1.5F);
        };
        if (pointerPressed_ && pressedRect_) draw(*pressedRect_, true);
        else if (clickFlashRect_) draw(*clickFlashRect_, false);
    }

    void click(const int pixelX, const int pixelY) {
        const auto [x, y] = toDips(pixelX, pixelY);
        for (std::size_t index = 0; index < navRects_.size(); ++index) {
            if (contains(navRects_[index], x, y)) {
                currentPage_ = index;
                if (currentPage_ == 1) loadHistory();
                if (currentPage_ == 5) loadProjects();
                if (currentPage_ == 6) loadProcessingJobs();
                InvalidateRect(window_, nullptr, FALSE);
                return;
            }
        }
        if (currentPage_ == 2) {
            if (contains(namingRect_, x, y)) toggleNormalizedNaming();
            for (std::size_t index = 0; index < templateRects_.size(); ++index) {
                if (contains(templateRects_[index], x, y)) applyTemplatePreset(index);
            }
            InvalidateRect(window_, nullptr, FALSE);
            return;
        }
        if (currentPage_ == 4) {
            if (contains(themeRect_, x, y)) toggleTheme();
            for (std::size_t index = 0; index < verificationModeRects_.size(); ++index) {
                if (contains(verificationModeRects_[index], x, y)) setVerificationMode(index);
            }
            for (std::size_t index = 0; index < timezoneRects_.size(); ++index) {
                if (contains(timezoneRects_[index], x, y)) setTimezonePreset(index);
            }
            InvalidateRect(window_, nullptr, FALSE);
            return;
        }
        if (currentPage_ == 5) {
            if (contains(projectLibraryRect_, x, y)) selectDestination();
            if (contains(newProjectRect_, x, y)) selectProject();
            if (contains(projectRefreshRect_, x, y)) loadProjects();
            if (contains(projectArchivedRect_, x, y)) {
                showArchivedProjects_ = !showArchivedProjects_;
                loadProjects();
            }
            for (std::size_t index = 0; index < projectOpenRects_.size(); ++index) {
                if (contains(projectOpenRects_[index], x, y)) {
                    openProject(index);
                    InvalidateRect(window_, nullptr, FALSE);
                    return;
                }
            }
            for (std::size_t index = 0; index < projectStateRects_.size(); ++index) {
                if (contains(projectStateRects_[index], x, y)) {
                    toggleProjectState(index);
                    InvalidateRect(window_, nullptr, FALSE);
                    return;
                }
            }
            for (std::size_t index = 0; index < projectSelectRects_.size(); ++index) {
                if (contains(projectSelectRects_[index], x, y)) {
                    activateProject(index);
                    InvalidateRect(window_, nullptr, FALSE);
                    return;
                }
            }
            for (std::size_t index = 0; index < projectSessionLinkRects_.size(); ++index) {
                if (contains(projectSessionLinkRects_[index], x, y)) {
                    assignSessionToActiveProject(projectSessionIndices_[index]);
                    InvalidateRect(window_, nullptr, FALSE);
                    return;
                }
            }
            InvalidateRect(window_, nullptr, FALSE);
            return;
        }
        if (currentPage_ == 6) {
            if (contains(processingRunRect_, x, y)) startProcessingQueue();
            if (contains(ffmpegPathRect_, x, y)) selectProcessorExecutable("ffmpeg_path", L"选择 ffmpeg.exe");
            if (contains(gyroflowPathRect_, x, y)) selectProcessorExecutable("gyroflow_path", L"选择 Gyroflow.exe");
            if (contains(ffmpegDownloadRect_, x, y)) openProcessorDownload(
                L"https://ffmpeg.org/download.html", L"已在浏览器打开 FFmpeg 官方下载页");
            if (contains(gyroflowDownloadRect_, x, y)) openProcessorDownload(
                L"https://gyroflow.xyz/download", L"已在浏览器打开 Gyroflow 官方下载页");
            for (std::size_t index = 0; index < processingRetryRects_.size(); ++index) {
                if (contains(processingRetryRects_[index], x, y)) retryProcessingJob(processingRetryIndices_[index]);
            }
            InvalidateRect(window_, nullptr, FALSE);
            return;
        }
        if (currentPage_ != 0) return;
        if (contains(addDeviceRect_, x, y)) {
            addManualDevice();
            InvalidateRect(window_, nullptr, FALSE);
            return;
        }
        if (contains(refreshRect_, x, y)) refreshDevices();
        for (std::size_t index = 0; index < correctionRects_.size(); ++index) {
            if (devices_[index].removable && contains(correctionRects_[index], x, y)) {
                correctDeviceProfile(index);
                InvalidateRect(window_, nullptr, FALSE);
                return;
            }
        }
        for (std::size_t index = 0; index < deviceRects_.size(); ++index) {
            if (contains(deviceRects_[index], x, y) && devices_[index].removable) {
                if (selected_ != index) {
                    importScope_ = ImportScope::All;
                    includedDirectories_.clear();
                }
                selected_ = index;
                preview_.reset();
            }
        }
        bool importing = false;
        {
            std::lock_guard lock(importMutex_);
            importing = importing_;
        }
        if (importing) {
            if (contains(destinationRect_, x, y) && importControl_) {
                if (importControl_->paused()) importControl_->resume();
                else importControl_->pause();
            }
            if (contains(importRect_, x, y) && importControl_) {
                importControl_->cancel();
                importThread_.request_stop();
            }
        } else {
            if (contains(proxyToggleRect_, x, y)) processingSelection_.proxy = !processingSelection_.proxy;
            if (contains(gyroflowToggleRect_, x, y)) processingSelection_.gyroflow = !processingSelection_.gyroflow;
            if (contains(processAllRect_, x, y)) {
                processingScope_ = ProcessingScope::AllImportedVideos;
                processingSelection_.sourceFiles.clear();
                processingSelection_.sourceDirectories.clear();
            }
            if (contains(processDirectoriesRect_, x, y)) selectProcessingDirectories();
            if (contains(processFilesRect_, x, y)) selectProcessingFiles();
            if (contains(projectRect_, x, y)) selectProject();
            if (contains(allScopeRect_, x, y)) {
                importScope_ = ImportScope::All;
                includedDirectories_.clear();
                preview_.reset();
                importStatus_ = L"已选择全部内容导入";
            }
            if (contains(partialScopeRect_, x, y)) selectPartialDirectories();
            if (contains(destinationRect_, x, y)) selectDestination();
            if (contains(importRect_, x, y) && selected_ != noSelection && !destination_.empty()) startImport();
        }
        startProbe();
        InvalidateRect(window_, nullptr, FALSE);
    }

    void loadHistory() {
        history_.clear();
        historyError_.clear();
        if (destination_.empty()) return;
        const auto database = destination_ / ".cardingest/catalog.db";
        if (!std::filesystem::exists(database)) return;
        try {
            cardingest::SQLiteCatalog catalog(database);
            history_ = catalog.recentImportSessions(50);
            libraryTemplate_ = catalog.defaultDirectoryTemplate();
            if (const auto theme = catalog.setting("theme")) lightTheme = *theme == "light";
            if (const auto mode = catalog.setting("verification_mode")) {
                verificationMode_ = *mode == "fast" ? cardingest::VerificationMode::Fast :
                    cardingest::VerificationMode::Strict;
            }
            if (const auto naming = catalog.setting("normalized_naming")) normalizedNaming_ = *naming == "true";
            if (const auto activeProject = catalog.setting("active_project")) projectName_ = *activeProject;
            if (const auto path = catalog.setting("ffmpeg_path")) processorConfig_.ffmpegExecutable = wide(*path);
            if (const auto path = catalog.setting("gyroflow_path")) processorConfig_.gyroflowExecutable = wide(*path);
            projects_ = catalog.projects(showArchivedProjects_);
            std::lock_guard lock(importMutex_);
            for (const auto& device : devices_) {
                if (const auto profile = catalog.deviceProfile(device.stableId);
                    profile && profile->userConfirmed) {
                    classifications_[device.stableId] = {profile->category, profile->manufacturer,
                        profile->model, 100, 1.0,
                        {{"profile.user_confirmed", "User-confirmed device profile", 100}}};
                    timezoneByDevice_[device.stableId] = profile->timezoneId;
                }
            }
        } catch (const std::exception& error) {
            historyError_ = wide(error.what());
        }
    }

    void loadProcessingJobs() {
        processingJobs_.clear();
        if (destination_.empty()) return;
        try {
            cardingest::SQLiteCatalog catalog(destination_ / ".cardingest/catalog.db");
            processingJobs_ = catalog.processingJobs(100);
            if (const auto path = catalog.setting("ffmpeg_path")) processorConfig_.ffmpegExecutable = wide(*path);
            if (const auto path = catalog.setting("gyroflow_path")) processorConfig_.gyroflowExecutable = wide(*path);
        } catch (const std::exception& error) {
            processingStatus_ = L"加载处理队列失败：" + wide(error.what());
        }
    }

    void startProcessingQueue() {
        if (destination_.empty() || processingRunning_) return;
        processingRunning_ = true;
        processingStatus_ = L"正在运行媒体处理队列…";
        const auto destination = destination_;
        const auto config = processorConfig_;
        processingThread_ = std::jthread([this, destination, config](const std::stop_token token) {
            try {
                cardingest::SQLiteCatalog catalog(destination / ".cardingest/catalog.db");
                cardingest::ProcessingPipeline pipeline(config);
                pipeline.runQueued(catalog, token, [&](const cardingest::ProcessingEvent& event) {
                    std::lock_guard lock(importMutex_);
                    processingStatus_ = (event.pluginId == "ffmpeg.proxy" ? L"代理：" : L"防抖：") +
                        event.inputPath.filename().wstring() + std::format(L"  {:.0f}%", event.progress * 100.0);
                    PostMessageW(window_, WM_APP + 4, 0, 0);
                });
                std::lock_guard lock(importMutex_);
                processingStatus_ = L"处理队列已完成";
            } catch (const std::exception& error) {
                std::lock_guard lock(importMutex_);
                processingStatus_ = L"处理队列失败：" + wide(error.what());
            }
            processingRunning_ = false;
            PostMessageW(window_, WM_APP + 4, 0, 0);
        });
    }

    void retryProcessingJob(const std::size_t jobIndex) {
        if (jobIndex >= processingJobs_.size() || destination_.empty()) return;
        try {
            cardingest::SQLiteCatalog catalog(destination_ / ".cardingest/catalog.db");
            catalog.retryProcessingJob(processingJobs_[jobIndex].jobId);
            loadProcessingJobs();
        } catch (const std::exception& error) {
            processingStatus_ = L"重新排队失败：" + wide(error.what());
        }
    }

    void selectProcessorExecutable(const std::string& settingKey, const wchar_t* title) {
        static constexpr COMDLG_FILTERSPEC filters[]{{L"Windows 程序", L"*.exe"}};
        const auto selected = pickFiles(title, {}, filters, 1);
        if (selected.empty() || destination_.empty()) return;
        try {
            cardingest::SQLiteCatalog catalog(destination_ / ".cardingest/catalog.db");
            catalog.setSetting(settingKey, utf8Path(selected.front()));
            if (settingKey == "ffmpeg_path") processorConfig_.ffmpegExecutable = selected.front();
            else processorConfig_.gyroflowExecutable = selected.front();
            loadProcessingJobs();
        } catch (const std::exception& error) {
            processingStatus_ = L"保存处理器路径失败：" + wide(error.what());
        }
    }

    void openProcessorDownload(const wchar_t* url, const wchar_t* successMessage) {
        const auto result = reinterpret_cast<INT_PTR>(
            ShellExecuteW(window_, L"open", url, nullptr, nullptr, SW_SHOWNORMAL));
        processingStatus_ = result > 32 ? successMessage :
            L"无法打开浏览器，请检查系统默认浏览器设置";
    }

    static std::wstring processingStateLabel(const cardingest::ProcessingJobState state) {
        switch (state) {
        case cardingest::ProcessingJobState::Queued: return L"等待中";
        case cardingest::ProcessingJobState::Running: return L"处理中";
        case cardingest::ProcessingJobState::Completed: return L"已完成";
        case cardingest::ProcessingJobState::Cancelled: return L"已取消";
        case cardingest::ProcessingJobState::Failed: return L"失败";
        }
        return L"未知";
    }

    void drawProcessingQueue(const D2D1_SIZE_F size, const float left) {
        std::wstring processingStatus;
        {
            std::lock_guard lock(importMutex_);
            processingStatus = processingStatus_;
        }
        const auto background = brush(color(0x0A0F16));
        target_->FillRectangle(D2D1::RectF(250, 18, size.width, size.height), background.Get());
        text(L"处理队列", D2D1::RectF(left, 35, 600, 78), titleFormat_.Get(), color(0xF2F7FA));
        text(L"导入和 BLAKE3 校验完成后运行；原始素材永不覆盖",
            D2D1::RectF(left, 82, size.width - 40, 108), bodyFormat_.Get(), color(0x8798A8));
        rounded(D2D1::RectF(left, 132, size.width - 30, 250), 15, color(0x111A24));
        cardingest::ProcessingPipeline pipeline(processorConfig_);
        const auto ffmpeg = pipeline.ffmpegExecutable();
        const auto gyroflow = pipeline.gyroflowExecutable();
        text(L"FFmpeg：" + (ffmpeg.empty() ? std::wstring(L"未找到") : ffmpeg.wstring()),
            D2D1::RectF(left + 20, 151, left + 480, 176), smallFormat_.Get(),
            ffmpeg.empty() ? color(0xDE9A82) : color(0x73C9BD));
        text(L"Gyroflow：" + (gyroflow.empty() ? std::wstring(L"未找到") : gyroflow.wstring()),
            D2D1::RectF(left + 20, 184, left + 480, 209), smallFormat_.Get(),
            gyroflow.empty() ? color(0xDE9A82) : color(0x73C9BD));
        ffmpegDownloadRect_ = D2D1::RectF(left + 500, 151, left + 620, 188);
        gyroflowDownloadRect_ = D2D1::RectF(left + 630, 151, left + 765, 188);
        processingRunRect_ = D2D1::RectF(left + 775, 151, left + 855, 232);
        ffmpegPathRect_ = D2D1::RectF(left + 500, 195, left + 620, 232);
        gyroflowPathRect_ = D2D1::RectF(left + 630, 195, left + 765, 232);
        rounded(ffmpegDownloadRect_, 10, color(0x18332F));
        rounded(gyroflowDownloadRect_, 10, color(0x18332F));
        rounded(ffmpegPathRect_, 10, color(0x1A2731));
        rounded(gyroflowPathRect_, 10, color(0x1A2731));
        rounded(processingRunRect_, 10, processingRunning_ ? color(0x203039) : color(0x18332F));
        text(L"↓ 下载 FFmpeg", D2D1::RectF(left + 521, 160, left + 606, 184), smallFormat_.Get(), color(0x9BEDE1));
        text(L"↓ 下载 Gyroflow", D2D1::RectF(left + 650, 160, left + 750, 184), smallFormat_.Get(), color(0x9BEDE1));
        text(L"设置路径", D2D1::RectF(left + 527, 204, left + 594, 228), smallFormat_.Get(), color(0xA8B8C5));
        text(L"设置路径", D2D1::RectF(left + 663, 204, left + 732, 228), smallFormat_.Get(), color(0xA8B8C5));
        text(processingRunning_ ? L"处理中" : L"运行", D2D1::RectF(left + 796, 181, left + 840, 207),
            buttonFormat_.Get(), processingRunning_ ? color(0x647683) : color(0x39D9C4));
        if (!processingStatus.empty()) text(processingStatus, D2D1::RectF(left, 258, size.width - 40, 282),
            smallFormat_.Get(), color(0x63DCCA));

        processingRetryRects_.clear();
        processingRetryIndices_.clear();
        float y = 298.0F;
        const std::size_t maximumRows = size.height > y ? static_cast<std::size_t>((size.height - y - 20) / 72) : 0;
        const std::size_t shown = (std::min)(processingJobs_.size(), maximumRows);
        for (std::size_t index = 0; index < shown; ++index) {
            const auto& job = processingJobs_[index];
            rounded(D2D1::RectF(left, y, size.width - 30, y + 62), 13, color(0x101923));
            text(job.pluginId == "ffmpeg.proxy" ? L"代理" : L"Gyroflow 防抖",
                D2D1::RectF(left + 18, y + 10, left + 150, y + 34), bodyFormat_.Get(), color(0xEDF4F7));
            text(job.inputPath.filename().wstring() + L"  →  " + job.outputPath.filename().wstring(),
                D2D1::RectF(left + 150, y + 11, size.width - 285, y + 34), smallFormat_.Get(), color(0x91A2B1));
            auto detail = processingStateLabel(job.state) + std::format(L"  ·  {:.0f}%", job.progress * 100.0);
            if (!job.errorDetail.empty()) detail += L"  ·  " + wide(job.errorDetail);
            text(detail, D2D1::RectF(left + 18, y + 38, size.width - 220, y + 58), smallFormat_.Get(),
                job.state == cardingest::ProcessingJobState::Failed ? color(0xDE9A82) : color(0x718495));
            D2D1_RECT_F retry{};
            if (job.state == cardingest::ProcessingJobState::Failed ||
                job.state == cardingest::ProcessingJobState::Cancelled ||
                (job.state == cardingest::ProcessingJobState::Running && !processingRunning_)) {
                retry = D2D1::RectF(size.width - 180, y + 13, size.width - 50, y + 50);
                rounded(retry, 9, color(0x18332F));
                text(L"重新排队", D2D1::RectF(size.width - 153, y + 22, size.width - 76, y + 45),
                    smallFormat_.Get(), color(0x9BEDE1));
            }
            processingRetryRects_.push_back(retry);
            processingRetryIndices_.push_back(index);
            y += 72.0F;
        }
        if (processingJobs_.empty()) {
            rounded(D2D1::RectF(left, 298, size.width - 30, 372), 13, color(0x101923));
            text(L"暂无处理任务", D2D1::RectF(left + 20, 315, size.width - 60, 343),
                headingFormat_.Get(), color(0x93A2B1));
            text(L"分析导入后勾选代理或 Gyroflow，并选择全部视频、目录或文件。",
                D2D1::RectF(left + 20, 346, size.width - 60, 368), smallFormat_.Get(), color(0x607383));
        }
    }

    void loadProjects() {
        projects_.clear();
        projectSessions_.clear();
        if (destination_.empty()) return;
        try {
            const auto projectsRoot = destination_ / "Projects";
            std::filesystem::create_directories(projectsRoot);
            std::filesystem::create_directories(destination_ / ".cardingest");
            cardingest::SQLiteCatalog catalog(destination_ / ".cardingest/catalog.db");
            std::error_code error;
            for (const auto& entry : std::filesystem::directory_iterator(projectsRoot, error)) {
                if (!entry.is_directory(error) || entry.path().filename() == L"_Archived") continue;
                const auto name = utf8Path(entry.path().filename());
                (void)catalog.ensureProject(name, entry.path());
            }
            if (const auto activeProject = catalog.setting("active_project")) projectName_ = *activeProject;
            projects_ = catalog.projects(showArchivedProjects_);
            projectSessions_ = catalog.recentImportSessions(40);
            const bool activeExists = projectName_.empty() || std::ranges::any_of(projects_, [&](const auto& project) {
                return project.state == "ACTIVE" && project.name == projectName_;
            });
            if (!activeExists) {
                projectName_.clear();
                catalog.setSetting("active_project", "");
            }
        } catch (const std::exception& error) {
            historyError_ = L"加载项目失败：" + wide(error.what());
        }
    }

    void assignSessionToActiveProject(const std::size_t sessionIndex) {
        if (sessionIndex >= projectSessions_.size() || destination_.empty() || projectName_.empty()) return;
        const auto project = std::ranges::find_if(projects_, [&](const auto& candidate) {
            return candidate.state == "ACTIVE" && candidate.name == projectName_;
        });
        if (project == projects_.end()) return;
        const auto session = projectSessions_[sessionIndex];
        try {
            cardingest::SQLiteCatalog catalog(destination_ / ".cardingest/catalog.db");
            const bool removeLink = session.projectName == projectName_;
            catalog.assignImportSessionProject(session.sessionId,
                removeLink ? std::nullopt : std::optional<std::int64_t>{project->projectId});
            importStatus_ = removeLink ?
                std::format(L"导入 #{} 已从项目移出，原素材位置保持不变", session.sessionId) :
                std::format(L"导入 #{} 已通过软件链接归入项目“{}”", session.sessionId, wide(projectName_));
            loadHistory();
            loadProjects();
        } catch (const std::exception& error) {
            historyError_ = L"更新素材项目链接失败：" + wide(error.what());
        }
    }

    void activateProject(const std::size_t index) {
        if (index >= projects_.size() || projects_[index].state != "ACTIVE") return;
        try {
            projectName_ = projects_[index].name;
            cardingest::SQLiteCatalog catalog(destination_ / ".cardingest/catalog.db");
            catalog.setSetting("active_project", projectName_);
            preview_.reset();
            importStatus_ = L"当前拷卡工程：" + wide(projectName_);
        } catch (const std::exception& error) {
            historyError_ = L"选择项目失败：" + wide(error.what());
        }
    }

    void openProject(const std::size_t index) {
        if (index >= projects_.size()) return;
        const auto path = projects_[index].rootPath.wstring();
        if (reinterpret_cast<INT_PTR>(ShellExecuteW(window_, L"open", path.c_str(), nullptr, nullptr,
                SW_SHOWNORMAL)) <= 32) {
            historyError_ = L"无法打开项目目录";
        }
    }

    void toggleProjectState(const std::size_t index) {
        if (index >= projects_.size() || destination_.empty()) return;
        auto project = projects_[index];
        try {
            cardingest::SQLiteCatalog catalog(destination_ / ".cardingest/catalog.db");
            if (project.state == "ACTIVE") {
                const auto message = L"归档项目“" + wide(project.name) +
                    L"”吗？\n\n这只会修改软件中的项目状态，不会移动或删除任何素材。";
                if (MessageBoxW(window_, message.c_str(), L"归档拷卡工程",
                        MB_ICONQUESTION | MB_YESNO | MB_DEFBUTTON2) != IDYES) return;
                catalog.updateProjectState(project.projectId, "ARCHIVED", project.rootPath);
                if (project.name == projectName_) {
                    projectName_.clear();
                    catalog.setSetting("active_project", "");
                    preview_.reset();
                }
                importStatus_ = L"项目已在软件中归档，磁盘素材没有发生变化";
            } else {
                catalog.updateProjectState(project.projectId, "ACTIVE", project.rootPath);
                importStatus_ = L"项目已恢复：" + wide(project.name);
            }
            loadProjects();
        } catch (const std::exception& error) {
            historyError_ = L"更新项目失败：" + wide(error.what());
        }
    }

    void drawPlanPreview(
        const D2D1_SIZE_F size,
        const float left,
        const float actionY,
        const cardingest::ImportPreview& preview) {
        const auto panel = D2D1::RectF(left + 14, 242, size.width - 44, actionY - 14);
        rounded(panel, 18, color(0x101923));
        const bool compact = actionY < 570.0F;
        const float titleY = compact ? 250.0F : 262.0F;
        text(L"导入计划已就绪", D2D1::RectF(left + 36, titleY, left + 330, titleY + 32),
            headingFormat_.Get(), color(0xEDF4F7));
        text(categoryLabel(preview.classification.category) + L"  ·  " +
                wide(preview.classification.model) + std::format(L"  ·  置信度 {:.0f}%",
                    preview.classification.confidence * 100.0),
            D2D1::RectF(left + 36, compact ? 282.0F : 299.0F, size.width - 70, compact ? 305.0F : 324.0F),
            smallFormat_.Get(), color(0x63DCCA));

        const float width = (size.width - left - 112) / 3.0F;
        const std::vector<std::pair<std::wstring, std::wstring>> metrics{
            {std::to_wstring(preview.newFiles), L"需要导入"},
            {std::to_wstring(preview.duplicates), L"内容重复"},
            {std::to_wstring(preview.conflicts), L"名称冲突"}};
        for (std::size_t index = 0; index < metrics.size(); ++index) {
            const float x = left + 36 + static_cast<float>(index) * (width + 12);
            const float metricsTop = compact ? 314.0F : 342.0F;
            const float metricsBottom = compact ? 374.0F : 410.0F;
            rounded(D2D1::RectF(x, metricsTop, x + width, metricsBottom), 12, color(0x18232D));
            text(metrics[index].first, D2D1::RectF(x + 14, metricsTop + 7, x + width - 10, metricsTop + 36),
                headingFormat_.Get(), index == 2 ? color(0xE4B46E) : color(0xEDF4F7));
            text(metrics[index].second, D2D1::RectF(x + 14, metricsBottom - 24, x + width - 10, metricsBottom - 3),
                smallFormat_.Get(), color(0x718495));
        }
        const float processingY = compact ? 382.0F : 418.0F;
        proxyToggleRect_ = D2D1::RectF(left + 36, processingY, left + 178, processingY + 34);
        gyroflowToggleRect_ = D2D1::RectF(left + 188, processingY, left + 346, processingY + 34);
        processAllRect_ = D2D1::RectF(left + 364, processingY, left + 456, processingY + 34);
        processDirectoriesRect_ = D2D1::RectF(left + 466, processingY, left + 574, processingY + 34);
        processFilesRect_ = D2D1::RectF(left + 584, processingY, left + 678, processingY + 34);
        rounded(proxyToggleRect_, 9, processingSelection_.proxy ? color(0x18332F) : color(0x1A2731));
        rounded(gyroflowToggleRect_, 9, processingSelection_.gyroflow ? color(0x18332F) : color(0x1A2731));
        rounded(processAllRect_, 9, processingScope_ == ProcessingScope::AllImportedVideos ? color(0x18332F) : color(0x1A2731));
        rounded(processDirectoriesRect_, 9, processingScope_ == ProcessingScope::SelectedDirectories ? color(0x18332F) : color(0x1A2731));
        rounded(processFilesRect_, 9, processingScope_ == ProcessingScope::SelectedFiles ? color(0x18332F) : color(0x1A2731));
        text(processingSelection_.proxy ? L"✓ 自动转代理" : L"自动转代理",
            D2D1::RectF(left + 52, processingY + 7, left + 166, processingY + 29), smallFormat_.Get(),
            processingSelection_.proxy ? color(0x9BEDE1) : color(0xA8B8C5));
        text(processingSelection_.gyroflow ? L"✓ Gyroflow 防抖" : L"Gyroflow 防抖",
            D2D1::RectF(left + 204, processingY + 7, left + 332, processingY + 29), smallFormat_.Get(),
            processingSelection_.gyroflow ? color(0x9BEDE1) : color(0xA8B8C5));
        text(L"全部视频", D2D1::RectF(left + 380, processingY + 7, left + 448, processingY + 29),
            smallFormat_.Get(), color(0xA8B8C5));
        text(L"选择目录", D2D1::RectF(left + 483, processingY + 7, left + 558, processingY + 29),
            smallFormat_.Get(), color(0xA8B8C5));
        text(L"选择文件", D2D1::RectF(left + 601, processingY + 7, left + 666, processingY + 29),
            smallFormat_.Get(), color(0xA8B8C5));
        if (compact) return;
        text(L"预计写入 " + dataSize(preview.transferBytes) + L"，默认执行完整 BLAKE3 目标复读校验",
            D2D1::RectF(left + 36, 462, size.width - 70, 488), bodyFormat_.Get(), color(0xB7C6D1));
        float y = 498.0F;
        const std::size_t shown = std::min<std::size_t>(preview.plan.size(), 4);
        for (std::size_t index = 0; index < shown && y + 25 < actionY - 18; ++index) {
            const auto& entry = preview.plan[index];
            text(entry.source.relativePath.wstring(), D2D1::RectF(left + 36, y, size.width - 280, y + 22),
                smallFormat_.Get(), color(0x91A2B1));
            std::wstring disposition = L"新增";
            auto tint = color(0x63DCCA);
            if (entry.disposition == cardingest::ImportDisposition::ExactDuplicate ||
                entry.disposition == cardingest::ImportDisposition::MovedDuplicate) {
                disposition = L"重复 · 跳过";
                tint = color(0x718495);
            } else if (entry.disposition == cardingest::ImportDisposition::NameCollision ||
                       entry.disposition == cardingest::ImportDisposition::ChangedSource) {
                disposition = L"冲突 · 安全改名";
                tint = color(0xE4B46E);
            }
            text(disposition, D2D1::RectF(size.width - 230, y, size.width - 70, y + 22),
                smallFormat_.Get(), tint);
            y += 28.0F;
        }
    }

    void drawVerification(const D2D1_SIZE_F size, const float left) {
        const auto background = brush(color(0x0A0F16));
        target_->FillRectangle(D2D1::RectF(250, 18, size.width, size.height), background.Get());
        text(L"校验中心", D2D1::RectF(left, 35, 600, 78), titleFormat_.Get(), color(0xF2F7FA));
        text(L"每次导入均生成 JSON 清单与标准 BLAKE3 校验文件",
            D2D1::RectF(left, 82, size.width - 40, 108), bodyFormat_.Get(), color(0x8798A8));
        if (destination_.empty()) {
            rounded(D2D1::RectF(left, 132, size.width - 30, 232), 15, color(0x111A24));
            text(L"请先选择目标资料库", D2D1::RectF(left + 24, 164, size.width - 60, 196),
                headingFormat_.Get(), color(0x93A2B1));
            return;
        }
        const auto reportDirectory = destination_ / ".cardingest/reports";
        float y = 132.0F;
        std::size_t shown = 0;
        std::error_code error;
        std::vector<std::filesystem::path> reports;
        if (std::filesystem::is_directory(reportDirectory, error)) {
            for (const auto& entry : std::filesystem::directory_iterator(reportDirectory, error)) {
                if (entry.path().extension() == L".json") reports.push_back(entry.path());
            }
            std::ranges::sort(reports, std::greater{}, [](const auto& path) { return path.filename(); });
        }
        const auto availableReportRows = size.height > 150.0F ?
            static_cast<std::size_t>((size.height - 142.0F) / 94.0F) : 0;
        for (const auto& report : reports) {
            if (shown++ >= std::min<std::size_t>(6, availableReportRows)) break;
            const auto checksum = report.parent_path() / (report.stem().wstring() + L".blake3");
            const bool complete = std::filesystem::is_regular_file(checksum, error);
            rounded(D2D1::RectF(left, y, size.width - 30, y + 82), 15, color(0x111A24));
            text(report.filename().wstring(), D2D1::RectF(left + 20, y + 14, size.width - 220, y + 39),
                bodyFormat_.Get(), color(0xEDF4F7));
            text(complete ? L"清单与校验文件均已提交" : L"校验文件缺失",
                D2D1::RectF(left + 20, y + 48, size.width - 220, y + 69),
                smallFormat_.Get(), complete ? color(0x718495) : color(0xE39A9A));
            text(complete ? L"BLAKE3 已记录" : L"需要检查", D2D1::RectF(size.width - 178, y + 30,
                size.width - 50, y + 54), smallFormat_.Get(), complete ? color(0x63DCCA) : color(0xE39A9A));
            y += 94.0F;
        }
        if (reports.empty()) {
            rounded(D2D1::RectF(left, y, size.width - 30, y + 100), 15, color(0x111A24));
            text(L"暂无校验报告", D2D1::RectF(left + 24, y + 28, size.width - 60, y + 58),
                headingFormat_.Get(), color(0x93A2B1));
        }
    }

    void drawHistory(const D2D1_SIZE_F size, const float left) {
        const auto background = brush(color(0x0A0F16));
        target_->FillRectangle(D2D1::RectF(250, 18, size.width, size.height), background.Get());
        text(L"导入历史", D2D1::RectF(left, 35, 600, 78), titleFormat_.Get(), color(0xF2F7FA));
        text(destination_.empty() ? L"选择目标资料库后加载历史记录" : destination_.wstring(),
            D2D1::RectF(left, 82, size.width - 40, 108), bodyFormat_.Get(), color(0x8798A8));
        if (!historyError_.empty()) {
            rounded(D2D1::RectF(left, 132, size.width - 30, 202), 15, color(0x2D1D22));
            text(historyError_, D2D1::RectF(left + 20, 154, size.width - 50, 188),
                bodyFormat_.Get(), color(0xE39A9A));
            return;
        }
        if (history_.empty()) {
            rounded(D2D1::RectF(left, 132, size.width - 30, 232), 15, color(0x111A24));
            text(L"暂无导入历史", D2D1::RectF(left + 24, 160, size.width - 60, 190),
                headingFormat_.Get(), color(0x93A2B1));
            text(L"完成首次导入后，会话、文件数量和校验结果会显示在这里。",
                D2D1::RectF(left + 24, 198, size.width - 60, 222), smallFormat_.Get(), color(0x607383));
            return;
        }
        float y = 132.0F;
        const auto availableHistoryRows = size.height > 150.0F ?
            static_cast<std::size_t>((size.height - 142.0F) / 94.0F) : 0;
        const std::size_t shown = std::min<std::size_t>(history_.size(),
            std::min<std::size_t>(6, availableHistoryRows));
        for (std::size_t index = 0; index < shown; ++index) {
            const auto& session = history_[index];
            rounded(D2D1::RectF(left, y, size.width - 30, y + 82), 15, color(0x111A24));
            text(std::format(L"导入 #{}", session.sessionId),
                D2D1::RectF(left + 20, y + 14, left + 180, y + 38),
                bodyFormat_.Get(), color(0xEDF4F7));
            const auto project = session.projectName.empty() ? std::wstring{} :
                L"项目 " + wide(session.projectName) + L"  ·  ";
            text(project + wide(session.startedUtc) + L"  ·  " + std::to_wstring(session.fileCount) +
                    L" 个文件  ·  " + capacity(session.completedBytes),
                D2D1::RectF(left + 20, y + 46, size.width - 240, y + 68),
                smallFormat_.Get(), color(0x718495));
            text(wide(session.state), D2D1::RectF(size.width - 145, y + 30, size.width - 50, y + 54),
                smallFormat_.Get(), session.state == "COMPLETED" ? color(0x63DCCA) : color(0xDE9A82));
            y += 94.0F;
        }
    }

    void drawProjects(const D2D1_SIZE_F size, const float left) {
        const auto background = brush(color(0x0A0F16));
        target_->FillRectangle(D2D1::RectF(250, 18, size.width, size.height), background.Get());
        text(L"项目管理", D2D1::RectF(left, 35, 620, 78), titleFormat_.Get(), color(0xF2F7FA));
        text(L"用软件逻辑链接整理已导入素材；原文件不会移动、复制或改名",
            D2D1::RectF(left, 82, size.width - 40, 108), bodyFormat_.Get(), color(0x8798A8));
        projectLibraryRect_ = D2D1::RectF();
        newProjectRect_ = D2D1::RectF();
        projectRefreshRect_ = D2D1::RectF();
        projectArchivedRect_ = D2D1::RectF();
        projectSelectRects_.clear();
        projectOpenRects_.clear();
        projectStateRects_.clear();
        projectSessionLinkRects_.clear();
        projectSessionIndices_.clear();

        if (destination_.empty()) {
            rounded(D2D1::RectF(left, 132, size.width - 30, 252), 16, color(0x111A24));
            text(L"请先选择项目资料库", D2D1::RectF(left + 24, 158, left + 320, 190),
                headingFormat_.Get(), color(0xEDF4F7));
            text(L"项目数据库、历史和校验报告将统一保存在资料库中。",
                D2D1::RectF(left + 24, 202, size.width - 250, 228), smallFormat_.Get(), color(0x718495));
            projectLibraryRect_ = D2D1::RectF(size.width - 210, 166, size.width - 50, 216);
            rounded(projectLibraryRect_, 12, color(0x39D9C4));
            text(L"选择目标资料库", D2D1::RectF(size.width - 184, 181, size.width - 72, 207),
                buttonFormat_.Get(), color(0x07100F));
            return;
        }

        rounded(D2D1::RectF(left, 132, size.width - 30, 232), 16, color(0x111A24));
        text(L"当前拷卡工程", D2D1::RectF(left + 20, 151, left + 220, 178),
            bodyFormat_.Get(), color(0xEDF4F7));
        text(projectName_.empty() ? L"未选择项目（资料库直接导入）" : wide(projectName_),
            D2D1::RectF(left + 20, 184, size.width - 480, 208), smallFormat_.Get(),
            projectName_.empty() ? color(0x718495) : color(0x63DCCA));
        text(L"● 软件软链接", D2D1::RectF(left + 20, 207, left + 170, 226),
            smallFormat_.Get(), color(0x73C9BD));
        text(L"素材仍保留在资料库原分类目录", D2D1::RectF(left + 142, 207, left + 390, 226),
            smallFormat_.Get(), color(0x607383));
        newProjectRect_ = D2D1::RectF(size.width - 430, 157, size.width - 285, 205);
        projectRefreshRect_ = D2D1::RectF(size.width - 273, 157, size.width - 163, 205);
        projectArchivedRect_ = D2D1::RectF(size.width - 151, 157, size.width - 50, 205);
        rounded(newProjectRect_, 11, color(0x18332F));
        rounded(projectRefreshRect_, 11, color(0x1A2731));
        rounded(projectArchivedRect_, 11, showArchivedProjects_ ? color(0x18332F) : color(0x1A2731));
        text(L"＋ 新建 / 选择", D2D1::RectF(size.width - 411, 172, size.width - 300, 197),
            smallFormat_.Get(), color(0x9BEDE1));
        text(L"刷新项目", D2D1::RectF(size.width - 250, 172, size.width - 180, 197),
            smallFormat_.Get(), color(0xA8B8C5));
        text(showArchivedProjects_ ? L"隐藏归档" : L"显示归档",
            D2D1::RectF(size.width - 132, 172, size.width - 67, 197),
            smallFormat_.Get(), showArchivedProjects_ ? color(0x9BEDE1) : color(0xA8B8C5));

        text(L"工程项目", D2D1::RectF(left, 252, left + 180, 282), headingFormat_.Get(), color(0xEAF0F4));
        if (projects_.size() > 3) {
            text(std::format(L"显示最近 {} / {} 个", size.height < 760.0F ? 2 : 3, projects_.size()),
                D2D1::RectF(left + 150, 258, left + 330, 280), smallFormat_.Get(), color(0x607383));
        }
        float y = 292.0F;
        const std::size_t maximumProjectRows = size.height < 760.0F ? 2 : 3;
        const std::size_t shown = (std::min)(projects_.size(), maximumProjectRows);
        for (std::size_t index = 0; index < shown; ++index) {
            const auto& project = projects_[index];
            const bool active = project.state == "ACTIVE" && project.name == projectName_;
            const auto row = D2D1::RectF(left, y, size.width - 30, y + 74);
            rounded(row, 15, active ? color(0x16312E) : color(0x111A24));
            rounded(D2D1::RectF(left + 15, y + 12, left + 65, y + 62), 13,
                active ? color(0x39D9C4) : color(0x1C2934));
            text(L"PR", D2D1::RectF(left + 27, y + 26, left + 58, y + 50),
                buttonFormat_.Get(), active ? color(0x07100F) : color(0x95A7B5));
            text(wide(project.name), D2D1::RectF(left + 80, y + 10, size.width - 480, y + 36),
                bodyFormat_.Get(), color(0xEEF4F8));
            const auto stats = std::format(L"{} 次导入  ·  {} 个已归类素材  ·  {}  ·  更新 {}",
                project.sessionCount, project.importedFiles, dataSize(project.importedBytes), wide(project.updatedUtc));
            text(stats, D2D1::RectF(left + 80, y + 43, size.width - 430, y + 65),
                smallFormat_.Get(), color(0x718495));

            auto selectRect = D2D1::RectF(size.width - 390, y + 18, size.width - 270, y + 56);
            if (project.state == "ARCHIVED") selectRect = D2D1::RectF();
            projectSelectRects_.push_back(selectRect);
            if (project.state == "ACTIVE") {
                rounded(selectRect, 10, active ? color(0x18332F) : color(0x1A2731));
                text(active ? L"当前项目" : L"设为当前",
                    D2D1::RectF(size.width - 365, y + 28, size.width - 292, y + 50),
                    smallFormat_.Get(), active ? color(0x9BEDE1) : color(0xA8B8C5));
            }
            const auto openRect = D2D1::RectF(size.width - 258, y + 18, size.width - 166, y + 56);
            const auto stateRect = D2D1::RectF(size.width - 154, y + 18, size.width - 50, y + 56);
            projectOpenRects_.push_back(openRect);
            projectStateRects_.push_back(stateRect);
            rounded(openRect, 10, color(0x1A2731));
            rounded(stateRect, 10, project.state == "ARCHIVED" ? color(0x18332F) : color(0x1A2731));
            text(L"项目目录", D2D1::RectF(size.width - 238, y + 28, size.width - 182, y + 50),
                smallFormat_.Get(), color(0xA8B8C5));
            text(project.state == "ARCHIVED" ? L"恢复项目" : L"归档项目",
                D2D1::RectF(size.width - 134, y + 28, size.width - 70, y + 50),
                smallFormat_.Get(), project.state == "ARCHIVED" ? color(0x9BEDE1) : color(0xDE9A82));
            y += 84.0F;
        }
        if (projects_.empty()) {
            rounded(D2D1::RectF(left, y, size.width - 30, y + 74), 15, color(0x111A24));
            text(showArchivedProjects_ ? L"暂无工程项目或归档" : L"暂无工程项目",
                D2D1::RectF(left + 24, y + 13, size.width - 60, y + 41),
                headingFormat_.Get(), color(0x93A2B1));
            text(L"点击“新建 / 选择”，在 Projects 目录中创建第一个拷卡工程。",
                D2D1::RectF(left + 24, y + 46, size.width - 60, y + 68),
                smallFormat_.Get(), color(0x607383));
            y += 84.0F;
        }

        const float materialTitleY = y + 8.0F;
        text(L"已导入素材归类", D2D1::RectF(left, materialTitleY, left + 240, materialTitleY + 30),
            headingFormat_.Get(), color(0xEAF0F4));
        text(L"点击按钮只更新项目链接，不操作磁盘文件",
            D2D1::RectF(left + 205, materialTitleY + 5, size.width - 50, materialTitleY + 27),
            smallFormat_.Get(), color(0x607383));

        float materialY = materialTitleY + 40.0F;
        const auto availableMaterialRows = size.height > materialY + 20.0F ?
            static_cast<std::size_t>((size.height - materialY - 16.0F) / 70.0F) : 0;
        std::size_t materialShown = 0;
        for (std::size_t index = 0; index < projectSessions_.size(); ++index) {
            const auto& session = projectSessions_[index];
            if (session.state != "COMPLETED" || session.importedFileCount == 0 ||
                materialShown >= availableMaterialRows) continue;
            rounded(D2D1::RectF(left, materialY, size.width - 30, materialY + 60), 13, color(0x101923));
            text(std::format(L"导入 #{}", session.sessionId),
                D2D1::RectF(left + 18, materialY + 9, left + 135, materialY + 33),
                bodyFormat_.Get(), color(0xEDF4F7));
            const auto owner = session.projectName.empty() ? L"未归入项目" : L"当前归属：" + wide(session.projectName);
            text(owner + L"  ·  " + std::to_wstring(session.importedFileCount) + L" 个素材  ·  " +
                    dataSize(session.completedBytes) + L"  ·  " + wide(session.startedUtc),
                D2D1::RectF(left + 145, materialY + 20, size.width - 225, materialY + 43),
                smallFormat_.Get(), session.projectName.empty() ? color(0x8A9AAA) : color(0x73C9BD));

            auto linkRect = D2D1::RectF();
            std::wstring action = L"先选择项目";
            if (!projectName_.empty()) {
                linkRect = D2D1::RectF(size.width - 190, materialY + 12, size.width - 50, materialY + 49);
                if (session.projectName == projectName_) action = L"移出当前项目";
                else if (session.projectName.empty()) action = L"归入当前项目";
                else action = L"转入当前项目";
            }
            projectSessionLinkRects_.push_back(linkRect);
            projectSessionIndices_.push_back(index);
            if (!projectName_.empty()) {
                rounded(linkRect, 10, session.projectName == projectName_ ? color(0x2B2528) : color(0x18332F));
            } else {
                rounded(D2D1::RectF(size.width - 190, materialY + 12, size.width - 50, materialY + 49),
                    10, color(0x18212A));
            }
            text(action, D2D1::RectF(size.width - 165, materialY + 22, size.width - 70, materialY + 44),
                smallFormat_.Get(), projectName_.empty() ? color(0x566675) :
                    session.projectName == projectName_ ? color(0xDE9A82) : color(0x9BEDE1));
            materialY += 70.0F;
            ++materialShown;
        }
        if (materialShown == 0) {
            rounded(D2D1::RectF(left, materialY, size.width - 30, materialY + 66), 13, color(0x101923));
            text(L"暂无可归类的已导入素材", D2D1::RectF(left + 20, materialY + 12, size.width - 60, materialY + 37),
                bodyFormat_.Get(), color(0x93A2B1));
            text(L"完成一次导入后，可以在这里把素材逻辑归入任意项目。",
                D2D1::RectF(left + 20, materialY + 39, size.width - 60, materialY + 60),
                smallFormat_.Get(), color(0x607383));
        }
    }

    void drawDirectoryRules(const D2D1_SIZE_F size, const float left) {
        const auto background = brush(color(0x0A0F16));
        target_->FillRectangle(D2D1::RectF(250, 18, size.width, size.height), background.Get());
        text(L"目录规则", D2D1::RectF(left, 35, 600, 78), titleFormat_.Get(), color(0xF2F7FA));
        text(L"目录变量会经过 Windows 非法字符、保留名和长度保护",
            D2D1::RectF(left, 82, size.width - 40, 108), bodyFormat_.Get(), color(0x8798A8));
        rounded(D2D1::RectF(left, 132, size.width - 30, 224), 15, color(0x111A24));
        text(L"当前模板", D2D1::RectF(left + 20, 150, left + 180, 176),
            bodyFormat_.Get(), color(0xEDF4F7));
        text(wide(libraryTemplate_), D2D1::RectF(left + 20, 186, size.width - 55, 212),
            smallFormat_.Get(), color(0x63DCCA));
        namingRect_ = D2D1::RectF(size.width - 250, 153, size.width - 50, 201);
        rounded(namingRect_, 11, color(0x1A2731));
        text(normalizedNaming_ ? L"命名：素材组规范化" : L"命名：保留原始文件名",
            D2D1::RectF(size.width - 226, 168, size.width - 68, 191),
            smallFormat_.Get(), color(0x9BEDE1));
        text(L"快速预设", D2D1::RectF(left, 252, left + 180, 282), headingFormat_.Get(), color(0xEAF0F4));
        const std::vector<std::pair<std::wstring, std::wstring>> presets{
            {L"完整分类", L"年份 / 日期 / 设备 / 型号 / 媒体类型"},
            {L"按月份归档", L"年份 / 月份 / 设备 / 媒体类型"},
            {L"月份与型号", L"月份 / 相机型号 / 媒体类型"},
            {L"按拍摄日期", L"完整日期 / 媒体类型"},
            {L"保留来源目录", L"年份 / 月份 / 原始目录 / 媒体类型"}};
        templateRects_.clear();
        const bool compact = size.height < 650.0F;
        float y = compact ? 286.0F : 298.0F;
        const float height = compact ? 58.0F : 76.0F;
        const float step = compact ? 66.0F : 88.0F;
        for (std::size_t index = 0; index < presets.size(); ++index) {
            const auto rect = D2D1::RectF(left, y, size.width - 30, y + height);
            templateRects_.push_back(rect);
            rounded(rect, 14, color(0x111A24));
            text(presets[index].first, D2D1::RectF(left + 20, y + 13, left + 210, y + 38),
                bodyFormat_.Get(), color(0xEDF4F7));
            text(presets[index].second, D2D1::RectF(left + 20, y + (compact ? 34.0F : 44.0F),
                size.width - 170, y + height - 8),
                smallFormat_.Get(), color(0x718495));
            text(L"使用", D2D1::RectF(size.width - 100, y + 27, size.width - 50, y + 50),
                buttonFormat_.Get(), color(0x39D9C4));
            y += step;
        }
    }

    void drawSettings(const D2D1_SIZE_F size, const float left) {
        const auto background = brush(color(0x0A0F16));
        target_->FillRectangle(D2D1::RectF(250, 18, size.width, size.height), background.Get());
        text(L"设置", D2D1::RectF(left, 35, 600, 78), titleFormat_.Get(), color(0xF2F7FA));
        text(L"界面与校验策略", D2D1::RectF(left, 82, 700, 108), bodyFormat_.Get(), color(0x8798A8));
        rounded(D2D1::RectF(left, 132, size.width - 30, 222), 15, color(0x111A24));
        text(L"界面主题", D2D1::RectF(left + 20, 153, left + 240, 180),
            bodyFormat_.Get(), color(0xEDF4F7));
        text(lightTheme ? L"当前使用浅色主题" : L"当前使用深色主题",
            D2D1::RectF(left + 20, 188, left + 280, 210), smallFormat_.Get(), color(0x718495));
        themeRect_ = D2D1::RectF(size.width - 180, 153, size.width - 50, 201);
        rounded(themeRect_, 12, color(0x18332F));
        text(lightTheme ? L"切换到深色" : L"切换到浅色",
            D2D1::RectF(size.width - 157, 168, size.width - 65, 190),
            buttonFormat_.Get(), color(0x39D9C4));
        rounded(D2D1::RectF(left, 240, size.width - 30, 330), 15, color(0x111A24));
        text(L"默认校验模式", D2D1::RectF(left + 20, 260, left + 260, 286),
            bodyFormat_.Get(), color(0xEDF4F7));
        text(verificationMode_ == cardingest::VerificationMode::Strict ?
                L"严格模式：复制后重新读取目标并比较完整 BLAKE3" :
                L"快速模式：复制时计算源 BLAKE3 并检查目标大小",
            D2D1::RectF(left + 20, 297, size.width - 280, 320), smallFormat_.Get(), color(0x63DCCA));
        verificationModeRects_.clear();
        const std::vector<std::wstring> modes{L"严格", L"快速"};
        float modeX = size.width - 220;
        for (const auto& mode : modes) {
            const auto rect = D2D1::RectF(modeX, 270, modeX + 78, 304);
            verificationModeRects_.push_back(rect);
            rounded(rect, 9, color(0x1A2731));
            text(mode, D2D1::RectF(modeX + 22, 278, modeX + 65, 300), smallFormat_.Get(), color(0x9BEDE1));
            modeX += 88;
        }
        const bool compact = size.height < 650.0F;
        const float timezoneTop = compact ? 338.0F : 348.0F;
        const float buttonTop = compact ? 415.0F : 434.0F;
        rounded(D2D1::RectF(left, timezoneTop, size.width - 30, buttonTop + 42), 15, color(0x111A24));
        text(L"设备拍摄时区", D2D1::RectF(left + 20, timezoneTop + 17, left + 260, timezoneTop + 44),
            bodyFormat_.Get(), color(0xEDF4F7));
        text(L"仅转换缺少时区的媒体元数据；文件系统时间不会被擅自偏移",
            D2D1::RectF(left + 20, timezoneTop + 48, size.width - 60, timezoneTop + 70),
            smallFormat_.Get(), color(0x718495));
        const std::vector<std::wstring> zones{L"不指定", L"中国标准时间", L"UTC"};
        timezoneRects_.clear();
        float x = left + 20;
        for (const auto& zone : zones) {
            const auto rect = D2D1::RectF(x, buttonTop, x + 132, buttonTop + 30);
            timezoneRects_.push_back(rect);
            rounded(rect, 9, color(0x1A2731));
            text(zone, D2D1::RectF(x + 15, buttonTop + 6, x + 120, buttonTop + 26),
                smallFormat_.Get(), color(0x9BEDE1));
            x += 144;
        }
    }

    void applyTemplatePreset(const std::size_t index) {
        static const std::vector<std::string> patterns{
            "{year}/{date}/{device_type}/{camera_model}/{media_type}",
            "{year}/{month}/{device_type}/{media_type}",
            "{month}/{camera_model}/{media_type}",
            "{date}/{media_type}",
            "{year}/{month}/{source_folder}/{media_type}"};
        if (index >= patterns.size()) return;
        libraryTemplate_ = patterns[index];
        if (destination_.empty()) return;
        try {
            cardingest::SQLiteCatalog catalog(destination_ / ".cardingest/catalog.db");
            catalog.setDefaultDirectoryTemplate(libraryTemplate_);
        } catch (const std::exception& error) {
            historyError_ = wide(error.what());
        }
    }

    void toggleNormalizedNaming() {
        normalizedNaming_ = !normalizedNaming_;
        preview_.reset();
        if (destination_.empty()) return;
        try {
            cardingest::SQLiteCatalog catalog(destination_ / ".cardingest/catalog.db");
            catalog.setSetting("normalized_naming", normalizedNaming_ ? "true" : "false");
        } catch (const std::exception& error) {
            historyError_ = wide(error.what());
        }
    }

    void toggleTheme() {
        lightTheme = !lightTheme;
        if (destination_.empty()) return;
        try {
            cardingest::SQLiteCatalog catalog(destination_ / ".cardingest/catalog.db");
            catalog.setSetting("theme", lightTheme ? "light" : "dark");
        } catch (const std::exception& error) {
            historyError_ = wide(error.what());
        }
    }

    void correctDeviceProfile(const std::size_t index) {
        if (index >= devices_.size()) return;
        std::lock_guard lock(importMutex_);
        auto& classification = classifications_[devices_[index].stableId];
        switch (classification.category) {
        case cardingest::DeviceCategory::Camera:
            classification.category = cardingest::DeviceCategory::ActionCamera; break;
        case cardingest::DeviceCategory::ActionCamera:
            classification.category = cardingest::DeviceCategory::Drone; break;
        case cardingest::DeviceCategory::Drone:
            classification.category = cardingest::DeviceCategory::AudioRecorder; break;
        case cardingest::DeviceCategory::AudioRecorder:
            classification.category = cardingest::DeviceCategory::GenericMedia; break;
        default:
            classification.category = cardingest::DeviceCategory::Camera; break;
        }
        classification.confidence = 1.0;
        classification.evidence.push_back({"profile.user_correction", "User corrected device type", 100});
        profileOverrides_[devices_[index].stableId] = {devices_[index].stableId,
            classification.category, classification.manufacturer, classification.model,
            timezoneByDevice_[devices_[index].stableId], true};
        preview_.reset();
        importStatus_ = destination_.empty() ? L"识别结果已修正；选择资料库后会记住" : L"识别结果已修正并记住";
        if (!destination_.empty()) {
            try {
                cardingest::SQLiteCatalog catalog(destination_ / ".cardingest/catalog.db");
                catalog.confirmDeviceProfile(profileOverrides_[devices_[index].stableId]);
            } catch (const std::exception& error) {
                importStatus_ = L"保存设备修正失败：" + wide(error.what());
            }
        }
    }

    void setTimezonePreset(const std::size_t index) {
        if (selected_ == noSelection || selected_ >= devices_.size()) {
            importStatus_ = L"请先在首页选择一张可移动存储卡";
            return;
        }
        static const std::vector<std::string> zones{"", "China Standard Time", "UTC"};
        if (index >= zones.size()) return;
        std::lock_guard lock(importMutex_);
        const auto& device = devices_[selected_];
        timezoneByDevice_[device.stableId] = zones[index];
        const auto found = classifications_.find(device.stableId);
        cardingest::DeviceClassification classification;
        if (found != classifications_.end()) classification = found->second;
        auto profile = cardingest::DeviceProfileRecord{device.stableId, classification.category,
            classification.manufacturer, classification.model, zones[index], true};
        profileOverrides_[device.stableId] = profile;
        preview_.reset();
        importStatus_ = destination_.empty() ? L"时区已选择；选择资料库后会记住" : L"设备时区已保存";
        if (!destination_.empty()) {
            try {
                cardingest::SQLiteCatalog catalog(destination_ / ".cardingest/catalog.db");
                catalog.confirmDeviceProfile(profile);
            } catch (const std::exception& error) {
                importStatus_ = L"保存时区失败：" + wide(error.what());
            }
        }
    }

    void setVerificationMode(const std::size_t index) {
        if (index > 1) return;
        verificationMode_ = index == 0 ? cardingest::VerificationMode::Strict :
            cardingest::VerificationMode::Fast;
        preview_.reset();
        if (destination_.empty()) return;
        try {
            cardingest::SQLiteCatalog catalog(destination_ / ".cardingest/catalog.db");
            catalog.setSetting("verification_mode",
                verificationMode_ == cardingest::VerificationMode::Strict ? "strict" : "fast");
        } catch (const std::exception& error) {
            importStatus_ = L"保存校验设置失败：" + wide(error.what());
        }
    }

    void startImport() {
        {
            std::lock_guard lock(importMutex_);
            if (importing_ || selected_ >= devices_.size()) return;
            importing_ = true;
            importStatus_ = L"正在准备严格校验导入…";
            importEvent_ = {};
            importControl_ = std::make_shared<cardingest::ImportControl>();
        }
        const auto source = devices_[selected_].rootPath;
        const auto destination = destination_;
        const auto verificationMode = verificationMode_;
        const auto includedDirectories = importScope_ == ImportScope::SelectedDirectories ?
            includedDirectories_ : std::vector<std::filesystem::path>{};
        const auto projectName = projectName_;
        const auto processingSelection = processingSelection_;
        const auto processorConfig = processorConfig_;
        std::shared_ptr<const cardingest::ImportPreview> preview;
        {
            std::lock_guard lock(importMutex_);
            preview = preview_;
        }
        importThread_ = std::jthread([this, source, destination, preview, verificationMode,
            includedDirectories, projectName, processingSelection, processorConfig](const std::stop_token token) {
            try {
                cardingest::ImportService service;
                const cardingest::ImportRequest request{source, destination,
                    verificationMode, importControl_, preview, includedDirectories, projectName};
                if (!preview) {
                    const auto analyzed = std::make_shared<cardingest::ImportPreview>(
                        service.analyze(request, token, [&](const cardingest::ImportEvent& event) {
                            std::lock_guard lock(importMutex_);
                            importEvent_ = event;
                            importStatus_ = wide(event.message);
                            PostMessageW(window_, WM_APP + 2, 0, 0);
                        }));
                    std::lock_guard lock(importMutex_);
                    preview_ = analyzed;
                    classifications_[analyzed->volume.stableId] = analyzed->classification;
                    importStatus_ = std::format(L"计划完成：导入 {}，跳过 {}，冲突 {}",
                        analyzed->newFiles, analyzed->duplicates, analyzed->conflicts);
                    importing_ = false;
                    PostMessageW(window_, WM_APP + 2, 0, 0);
                    return;
                }
                const auto summary = service.run(request, token, [&](const cardingest::ImportEvent& event) {
                    std::lock_guard lock(importMutex_);
                    importEvent_ = event;
                    importStatus_ = wide(event.message);
                    PostMessageW(window_, WM_APP + 2, 0, 0);
                });
                std::size_t queued = 0;
                if (processingSelection.proxy || processingSelection.gyroflow) {
                    cardingest::SQLiteCatalog catalog(destination / ".cardingest/catalog.db");
                    cardingest::ProcessingPipeline pipeline(processorConfig);
                    queued = pipeline.enqueue(catalog, summary.sessionId, source, destination,
                        preview->plan, processingSelection);
                    if (queued > 0) {
                        {
                            std::lock_guard lock(importMutex_);
                            importStatus_ = std::format(L"导入完成，已排队 {} 个处理任务", queued);
                        }
                        PostMessageW(window_, WM_APP + 4, 0, 0);
                        pipeline.runQueued(catalog, token, [&](const cardingest::ProcessingEvent& event) {
                            std::lock_guard lock(importMutex_);
                            importStatus_ = (event.pluginId == "ffmpeg.proxy" ? L"正在生成代理：" : L"正在防抖：") +
                                event.inputPath.filename().wstring() + std::format(L"  {:.0f}%", event.progress * 100.0);
                            PostMessageW(window_, WM_APP + 2, 0, 0);
                        });
                    }
                }
                std::lock_guard lock(importMutex_);
                importStatus_ = queued == 0 ? std::format(L"导入完成：新增 {}，跳过 {}",
                    summary.imported, summary.skipped) : std::format(L"导入和自动处理完成：新增 {}，处理任务 {}",
                    summary.imported, queued);
                preview_.reset();
                importing_ = false;
            } catch (const cardingest::TransferError& error) {
                std::lock_guard lock(importMutex_);
                importStatus_ = L"导入停止 [" + wide(error.code()) + L"]：" + wide(error.what()) +
                    L"；建议：" + wide(error.recoveryAction());
                importing_ = false;
            } catch (const std::exception& error) {
                std::lock_guard lock(importMutex_);
                importStatus_ = L"导入失败：" + wide(error.what());
                importing_ = false;
            }
            PostMessageW(window_, WM_APP + 3, 0, 0);
        });
    }

    void startProbe() {
        if (selected_ == noSelection || selected_ >= devices_.size()) return;
        const auto id = devices_[selected_].stableId;
        {
            std::lock_guard lock(importMutex_);
            if (classifications_.contains(id) || probingDevice_ == id) return;
            probingDevice_ = id;
        }
        const auto device = devices_[selected_];
        probeThread_.request_stop();
        probeThread_ = std::jthread([this, id, device](const std::stop_token token) {
            cardingest::FilesystemMediaScanner scanner(
                std::make_shared<cardingest::WindowsShellMetadataProvider>());
            const auto files = scanner.scan(device.rootPath, token);
            if (!token.stop_requested()) {
                cardingest::RuleBasedDeviceClassifier classifier;
                const auto result = classifier.classify(device, files);
                SourceStats stats;
                for (const auto& file : files) {
                    stats.bytes += file.size;
                    switch (file.mediaType) {
                    case cardingest::MediaType::Photo:
                    case cardingest::MediaType::RawPhoto: ++stats.photos; break;
                    case cardingest::MediaType::Video: ++stats.videos; break;
                    case cardingest::MediaType::Audio: ++stats.audio; break;
                    case cardingest::MediaType::Sidecar: ++stats.sidecars; break;
                    case cardingest::MediaType::Unknown: break;
                    }
                }
                std::lock_guard lock(importMutex_);
                classifications_[id] = result;
                sourceStats_[id] = stats;
                probingDevice_.clear();
            }
            PostMessageW(window_, WM_APP + 2, 0, 0);
        });
    }

    std::optional<std::filesystem::path> pickFolder(
        const wchar_t* title,
        const std::filesystem::path& initial = {}) const {
        ComPtr<IFileDialog> dialog;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(&dialog)))) return std::nullopt;
        DWORD options = 0;
        dialog->GetOptions(&options);
        dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
        dialog->SetTitle(title);
        if (!initial.empty()) {
            ComPtr<IShellItem> initialItem;
            if (SUCCEEDED(SHCreateItemFromParsingName(initial.c_str(), nullptr,
                    IID_PPV_ARGS(&initialItem)))) dialog->SetFolder(initialItem.Get());
        }
        if (FAILED(dialog->Show(window_))) return std::nullopt;
        ComPtr<IShellItem> item;
        if (FAILED(dialog->GetResult(&item))) return std::nullopt;
        PWSTR path = nullptr;
        if (FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return std::nullopt;
        std::filesystem::path result(path);
        CoTaskMemFree(path);
        return result;
    }

    std::vector<std::filesystem::path> pickFolders(
        const wchar_t* title,
        const std::filesystem::path& initial) const {
        ComPtr<IFileOpenDialog> dialog;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(&dialog)))) return {};
        DWORD options = 0;
        dialog->GetOptions(&options);
        dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM |
            FOS_PATHMUSTEXIST | FOS_ALLOWMULTISELECT);
        dialog->SetTitle(title);
        ComPtr<IShellItem> initialItem;
        if (SUCCEEDED(SHCreateItemFromParsingName(initial.c_str(), nullptr,
                IID_PPV_ARGS(&initialItem)))) dialog->SetFolder(initialItem.Get());
        if (FAILED(dialog->Show(window_))) return {};
        ComPtr<IShellItemArray> items;
        if (FAILED(dialog->GetResults(&items))) return {};
        DWORD count = 0;
        items->GetCount(&count);
        std::vector<std::filesystem::path> result;
        for (DWORD index = 0; index < count; ++index) {
            ComPtr<IShellItem> item;
            if (FAILED(items->GetItemAt(index, &item))) continue;
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                result.emplace_back(path);
                CoTaskMemFree(path);
            }
        }
        return result;
    }

    std::vector<std::filesystem::path> pickFiles(
        const wchar_t* title,
        const std::filesystem::path& initial,
        const COMDLG_FILTERSPEC* filters = nullptr,
        const UINT filterCount = 0) const {
        ComPtr<IFileOpenDialog> dialog;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(&dialog)))) return {};
        DWORD options = 0;
        dialog->GetOptions(&options);
        dialog->SetOptions(options | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST |
            FOS_FILEMUSTEXIST | FOS_ALLOWMULTISELECT);
        dialog->SetTitle(title);
        if (filters && filterCount) dialog->SetFileTypes(filterCount, filters);
        ComPtr<IShellItem> initialItem;
        if (!initial.empty() && SUCCEEDED(SHCreateItemFromParsingName(initial.c_str(), nullptr,
                IID_PPV_ARGS(&initialItem)))) dialog->SetFolder(initialItem.Get());
        if (FAILED(dialog->Show(window_))) return {};
        ComPtr<IShellItemArray> items;
        if (FAILED(dialog->GetResults(&items))) return {};
        DWORD count = 0;
        items->GetCount(&count);
        std::vector<std::filesystem::path> result;
        for (DWORD index = 0; index < count; ++index) {
            ComPtr<IShellItem> item;
            PWSTR path = nullptr;
            if (SUCCEEDED(items->GetItemAt(index, &item)) &&
                SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
                result.emplace_back(path);
                CoTaskMemFree(path);
            }
        }
        return result;
    }

    static bool pathInside(
        const std::filesystem::path& candidate,
        const std::filesystem::path& root) {
        const auto relative = candidate.lexically_normal().lexically_relative(root.lexically_normal());
        if (relative.empty()) return candidate.lexically_normal() == root.lexically_normal();
        return *relative.begin() != L"..";
    }

    void addManualDevice() {
        const auto selectedPath = pickFolder(L"加入新设备或媒体目录");
        if (!selectedPath) return;
        try {
            const auto root = std::filesystem::weakly_canonical(*selectedPath);
            cardingest::VolumeInfo volume;
            volume.rootPath = root;
            volume.stableId = "manual:" + utf8Path(root);
            volume.label = utf8Path(root.filename().empty() ? root : root.filename());
            volume.fileSystem = "Folder";
            volume.busType = "Manual";
            volume.removable = true;
            std::error_code error;
            const auto space = std::filesystem::space(root, error);
            if (!error) {
                volume.capacityBytes = space.capacity;
                volume.freeBytes = space.available;
            }
            const auto existing = std::ranges::find_if(manualDevices_, [&](const auto& item) {
                return item.stableId == volume.stableId;
            });
            if (existing == manualDevices_.end()) manualDevices_.push_back(volume);
            refreshDevices();
            const auto added = std::ranges::find_if(devices_, [&](const auto& item) {
                return item.stableId == volume.stableId;
            });
            if (added != devices_.end()) selected_ = static_cast<std::size_t>(added - devices_.begin());
            importScope_ = ImportScope::All;
            includedDirectories_.clear();
            preview_.reset();
            importStatus_ = L"新设备已加入并开始识别：" + root.wstring();
            startProbe();
        } catch (const std::exception& error) {
            importStatus_ = L"加入设备失败：" + wide(error.what());
        }
    }

    void selectPartialDirectories() {
        if (selected_ == noSelection || selected_ >= devices_.size()) {
            importStatus_ = L"请先选择一个设备";
            return;
        }
        const auto source = std::filesystem::weakly_canonical(devices_[selected_].rootPath);
        auto directories = pickFolders(L"选择要导入的一个或多个目录", source);
        if (directories.empty()) return;
        std::vector<std::filesystem::path> valid;
        try {
            for (const auto& directory : directories) {
                const auto canonical = std::filesystem::weakly_canonical(directory);
                if (!pathInside(canonical, source)) {
                    importStatus_ = L"部分导入目录必须位于当前设备中";
                    return;
                }
                if (canonical == source) {
                    importScope_ = ImportScope::All;
                    includedDirectories_.clear();
                    preview_.reset();
                    importStatus_ = L"选择了设备根目录，将导入全部内容";
                    return;
                }
                valid.push_back(canonical);
            }
        } catch (const std::exception& error) {
            importStatus_ = L"读取目录失败：" + wide(error.what());
            return;
        }
        std::ranges::sort(valid);
        valid.erase(std::unique(valid.begin(), valid.end()), valid.end());
        includedDirectories_ = std::move(valid);
        importScope_ = ImportScope::SelectedDirectories;
        preview_.reset();
        importStatus_ = std::format(L"已选择 {} 个目录进行部分导入", includedDirectories_.size());
    }

    void selectProcessingDirectories() {
        if (selected_ == noSelection || selected_ >= devices_.size()) return;
        const auto source = std::filesystem::weakly_canonical(devices_[selected_].rootPath);
        auto directories = pickFolders(L"选择导入后要自动处理的目录", source);
        if (directories.empty()) return;
        for (const auto& directory : directories) {
            if (!pathInside(std::filesystem::weakly_canonical(directory), source)) {
                importStatus_ = L"处理目录必须位于当前导入设备中";
                return;
            }
        }
        processingSelection_.sourceDirectories = std::move(directories);
        processingSelection_.sourceFiles.clear();
        processingScope_ = ProcessingScope::SelectedDirectories;
        importStatus_ = std::format(L"将自动处理所选 {} 个目录内的视频", processingSelection_.sourceDirectories.size());
    }

    void selectProcessingFiles() {
        if (selected_ == noSelection || selected_ >= devices_.size()) return;
        static constexpr COMDLG_FILTERSPEC filters[]{
            {L"视频素材", L"*.mp4;*.mov;*.mxf;*.mkv;*.webm;*.insv;*.braw"},
            {L"所有文件", L"*.*"}};
        const auto source = std::filesystem::weakly_canonical(devices_[selected_].rootPath);
        auto files = pickFiles(L"选择导入后要自动处理的视频素材", source, filters, 2);
        if (files.empty()) return;
        for (const auto& file : files) {
            if (!pathInside(std::filesystem::weakly_canonical(file), source)) {
                importStatus_ = L"处理素材必须位于当前导入设备中";
                return;
            }
        }
        processingSelection_.sourceFiles = std::move(files);
        processingSelection_.sourceDirectories.clear();
        processingScope_ = ProcessingScope::SelectedFiles;
        importStatus_ = std::format(L"将自动处理所选 {} 个视频", processingSelection_.sourceFiles.size());
    }

    void selectProject() {
        if (destination_.empty()) {
            importStatus_ = L"请先选择目标资料库，再新建或选择项目";
            return;
        }
        try {
            const auto projectsRoot = destination_ / "Projects";
            std::filesystem::create_directories(projectsRoot);
            std::filesystem::create_directories(destination_ / ".cardingest");
            const auto selectedPath = pickFolder(
                L"新建或选择项目（可在此窗口中点击“新建文件夹”）", projectsRoot);
            if (!selectedPath) return;
            const auto root = std::filesystem::weakly_canonical(projectsRoot);
            const auto selectedProject = std::filesystem::weakly_canonical(*selectedPath);
            if (!pathInside(selectedProject, root)) {
                importStatus_ = L"项目必须建立在资料库的 Projects 目录中";
                return;
            }
            projectName_ = selectedProject == root ? std::string{} : utf8Path(selectedProject.filename());
            preview_.reset();
            cardingest::SQLiteCatalog catalog(destination_ / ".cardingest/catalog.db");
            if (projectName_.empty()) {
                catalog.setSetting("active_project", "");
                importStatus_ = L"已切换为资料库直接导入";
            } else {
                (void)catalog.ensureProject(projectName_, selectedProject);
                catalog.setSetting("active_project", projectName_);
                importStatus_ = L"当前拷卡工程：" + wide(projectName_);
            }
            loadProjects();
        } catch (const std::exception& error) {
            importStatus_ = L"创建项目失败：" + wide(error.what());
        }
    }

    void selectDestination() {
        ComPtr<IFileDialog> dialog;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                IID_PPV_ARGS(&dialog)))) return;
        DWORD options = 0;
        dialog->GetOptions(&options);
        dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
        dialog->SetTitle(L"选择 CardIngest 目标资料库");
        if (FAILED(dialog->Show(window_))) return;
        ComPtr<IShellItem> item;
        if (FAILED(dialog->GetResult(&item))) return;
        PWSTR path = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
            destination_ = path;
            CoTaskMemFree(path);
            projectName_.clear();
            loadHistory();
            loadProjects();
            try {
                cardingest::SQLiteCatalog catalog(destination_ / ".cardingest/catalog.db");
                for (const auto& [id, profile] : profileOverrides_) catalog.confirmDeviceProfile(profile);
            } catch (const std::exception& error) {
                importStatus_ = L"保存设备档案失败：" + wide(error.what());
            }
            preview_.reset();
        }
    }

    static constexpr std::size_t noSelection = static_cast<std::size_t>(-1);
    static constexpr UINT_PTR clickFeedbackTimerId = 1;
    HWND window_{nullptr};
    ComPtr<ID2D1Factory> factory_;
    ComPtr<ID2D1HwndRenderTarget> target_;
    ComPtr<IDWriteFactory> writeFactory_;
    ComPtr<IDWriteTextFormat> titleFormat_, headingFormat_, bodyFormat_, smallFormat_, buttonFormat_;
    cardingest::WindowsDeviceMonitor monitor_;
    std::vector<cardingest::VolumeInfo> devices_;
    std::vector<cardingest::VolumeInfo> manualDevices_;
    std::vector<D2D1_RECT_F> deviceRects_;
    std::vector<D2D1_RECT_F> correctionRects_;
    std::vector<D2D1_RECT_F> navRects_;
    std::vector<D2D1_RECT_F> templateRects_;
    std::vector<D2D1_RECT_F> timezoneRects_;
    std::vector<D2D1_RECT_F> verificationModeRects_;
    std::vector<D2D1_RECT_F> projectSelectRects_;
    std::vector<D2D1_RECT_F> projectOpenRects_;
    std::vector<D2D1_RECT_F> projectStateRects_;
    std::vector<D2D1_RECT_F> projectSessionLinkRects_;
    std::vector<std::size_t> projectSessionIndices_;
    std::vector<D2D1_RECT_F> processingRetryRects_;
    std::vector<std::size_t> processingRetryIndices_;
    D2D1_RECT_F refreshRect_{}, addDeviceRect_{}, destinationRect_{}, importRect_{}, themeRect_{}, namingRect_{};
    D2D1_RECT_F projectRect_{}, allScopeRect_{}, partialScopeRect_{};
    D2D1_RECT_F projectLibraryRect_{}, newProjectRect_{}, projectRefreshRect_{}, projectArchivedRect_{};
    D2D1_RECT_F proxyToggleRect_{}, gyroflowToggleRect_{}, processAllRect_{}, processDirectoriesRect_{}, processFilesRect_{};
    D2D1_RECT_F processingRunRect_{}, ffmpegPathRect_{}, gyroflowPathRect_{};
    D2D1_RECT_F ffmpegDownloadRect_{}, gyroflowDownloadRect_{};
    std::size_t selected_{noSelection};
    std::filesystem::path destination_;
    ImportScope importScope_{ImportScope::All};
    std::vector<std::filesystem::path> includedDirectories_;
    std::string projectName_;
    std::size_t currentPage_{0};
    std::vector<cardingest::ImportSessionRecord> history_;
    std::vector<cardingest::ProjectRecord> projects_;
    std::vector<cardingest::ImportSessionRecord> projectSessions_;
    std::vector<cardingest::ProcessingJobRecord> processingJobs_;
    bool showArchivedProjects_{false};
    std::wstring historyError_;
    std::string libraryTemplate_{"{year}/{date}/{device_type}/{camera_model}/{media_type}"};
    cardingest::VerificationMode verificationMode_{cardingest::VerificationMode::Strict};
    bool normalizedNaming_{false};
    std::jthread importThread_;
    std::mutex importMutex_;
    bool importing_{false};
    cardingest::ImportEvent importEvent_;
    std::wstring importStatus_;
    std::shared_ptr<cardingest::ImportControl> importControl_;
    std::shared_ptr<const cardingest::ImportPreview> preview_;
    cardingest::ProcessingSelection processingSelection_;
    ProcessingScope processingScope_{ProcessingScope::AllImportedVideos};
    cardingest::ProcessingPluginConfig processorConfig_;
    std::jthread processingThread_;
    std::atomic_bool processingRunning_{false};
    std::wstring processingStatus_;
    std::jthread probeThread_;
    std::string probingDevice_;
    std::map<std::string, cardingest::DeviceClassification> classifications_;
    std::map<std::string, cardingest::DeviceProfileRecord> profileOverrides_;
    std::map<std::string, std::string> timezoneByDevice_;
    std::map<std::string, SourceStats> sourceStats_;
    bool pointerPressed_{false};
    std::optional<D2D1_RECT_F> pressedRect_;
    std::optional<D2D1_RECT_F> clickFlashRect_;
};

} // namespace

int WINAPI wWinMain(HINSTANCE instance, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    int argumentCount = 0;
    PWSTR* arguments = CommandLineToArgvW(GetCommandLineW(), &argumentCount);
    std::filesystem::path initialDestination;
    std::size_t initialPage = 0;
    for (int index = 1; arguments && index < argumentCount; ++index) {
        if (std::wstring_view(arguments[index]) == L"--library" && index + 1 < argumentCount) {
            initialDestination = arguments[++index];
        } else if (std::wstring_view(arguments[index]) == L"--history") {
            initialPage = 1;
        } else if (std::wstring_view(arguments[index]) == L"--rules") {
            initialPage = 2;
        } else if (std::wstring_view(arguments[index]) == L"--verification") {
            initialPage = 3;
        } else if (std::wstring_view(arguments[index]) == L"--settings") {
            initialPage = 4;
        } else if (std::wstring_view(arguments[index]) == L"--projects") {
            initialPage = 5;
        } else if (std::wstring_view(arguments[index]) == L"--processing") {
            initialPage = 6;
        } else if (std::wstring_view(arguments[index]) == L"--light") {
            lightTheme = true;
        }
    }
    if (arguments) LocalFree(arguments);
    App app;
    const int result = app.initialize(instance, std::move(initialDestination), initialPage) ? app.run() : 1;
    if (SUCCEEDED(com)) CoUninitialize();
    return result;
}
