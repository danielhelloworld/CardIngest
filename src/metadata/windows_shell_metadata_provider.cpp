#include "cardingest/metadata/windows_shell_metadata_provider.hpp"

#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#include <propsys.h>
#include <propkey.h>
#include <propvarutil.h>
#include <shobjidl.h>

#include <array>
#include <chrono>
#include <fstream>
#include <optional>
#include <string>

namespace cardingest {
namespace {

class ComApartment {
public:
    ComApartment() : result_(CoInitializeEx(nullptr, COINIT_MULTITHREADED)) {}
    ~ComApartment() {
        if (result_ == S_OK || result_ == S_FALSE) CoUninitialize();
    }
    [[nodiscard]] bool usable() const {
        return SUCCEEDED(result_) || result_ == RPC_E_CHANGED_MODE;
    }

private:
    HRESULT result_;
};

class PropertyValue {
public:
    PropertyValue() { PropVariantInit(&value_); }
    ~PropertyValue() { PropVariantClear(&value_); }
    PROPVARIANT* put() { return &value_; }
    const PROPVARIANT& get() const { return value_; }

private:
    PROPVARIANT value_{};
};

class PropertyStore {
public:
    ~PropertyStore() {
        if (store_) store_->Release();
    }
    IPropertyStore** put() { return &store_; }
    IPropertyStore* get() const { return store_; }

private:
    IPropertyStore* store_{nullptr};
};

bool hasPlausibleSignature(const MediaFile& file) {
    if (file.mediaType == MediaType::Sidecar || file.size < 4) return false;
    std::array<unsigned char, 16> bytes{};
    std::ifstream input(file.sourcePath, std::ios::binary);
    if (!input.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
        if (input.gcount() < 4) return false;
    }
    const auto matches = [&](const std::size_t offset, const char* signature, const std::size_t length) {
        if (offset + length > static_cast<std::size_t>(input.gcount())) return false;
        for (std::size_t index = 0; index < length; ++index) {
            if (bytes[offset + index] != static_cast<unsigned char>(signature[index])) return false;
        }
        return true;
    };
    if (file.mediaType == MediaType::Photo || file.mediaType == MediaType::RawPhoto) {
        return (bytes[0] == 0xFF && bytes[1] == 0xD8) || matches(0, "\x89PNG", 4) ||
               matches(0, "II*\0", 4) || matches(0, "MM\0*", 4) || matches(4, "ftyp", 4);
    }
    if (file.mediaType == MediaType::Video) {
        return matches(4, "ftyp", 4) || matches(0, "RIFF", 4) ||
               (bytes[0] == 0x06 && bytes[1] == 0x0E && bytes[2] == 0x2B && bytes[3] == 0x34);
    }
    if (file.mediaType == MediaType::Audio) {
        return matches(0, "RIFF", 4) || matches(0, "fLaC", 4) || matches(0, "ID3", 3) ||
               (bytes[0] == 0xFF && (bytes[1] & 0xE0) == 0xE0);
    }
    return false;
}

std::string propertyString(IPropertyStore* store, const PROPERTYKEY& key) {
    PropertyValue value;
    if (FAILED(store->GetValue(key, value.put()))) return {};
    std::array<wchar_t, 1024> buffer{};
    if (FAILED(PropVariantToString(value.get(), buffer.data(), static_cast<UINT>(buffer.size())))) return {};
    const std::wstring wide(buffer.data());
    if (wide.empty()) return {};
    const int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(),
        static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (count <= 0) return {};
    std::string utf8(static_cast<std::size_t>(count), '\0');
    WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.data(), static_cast<int>(wide.size()),
        utf8.data(), count, nullptr, nullptr);
    return utf8;
}

std::optional<std::uint64_t> propertyUInt64(IPropertyStore* store, const PROPERTYKEY& key) {
    PropertyValue value;
    if (FAILED(store->GetValue(key, value.put()))) return std::nullopt;
    ULONGLONG converted = 0;
    if (FAILED(PropVariantToUInt64(value.get(), &converted))) return std::nullopt;
    return static_cast<std::uint64_t>(converted);
}

std::optional<std::uint32_t> propertyUInt32(IPropertyStore* store, const PROPERTYKEY& key) {
    PropertyValue value;
    if (FAILED(store->GetValue(key, value.put()))) return std::nullopt;
    ULONG converted = 0;
    if (FAILED(PropVariantToUInt32(value.get(), &converted))) return std::nullopt;
    return static_cast<std::uint32_t>(converted);
}

std::optional<CaptureTimestamp> propertyTimestamp(
    IPropertyStore* store,
    const PROPERTYKEY& key,
    const TimeSource source,
    const double confidence) {
    PropertyValue value;
    if (FAILED(store->GetValue(key, value.put())) || value.get().vt != VT_FILETIME) return std::nullopt;
    ULARGE_INTEGER ticks{};
    ticks.LowPart = value.get().filetime.dwLowDateTime;
    ticks.HighPart = value.get().filetime.dwHighDateTime;
    constexpr std::uint64_t windowsToUnixEpoch = 116444736000000000ULL;
    if (ticks.QuadPart < windowsToUnixEpoch) return std::nullopt;
    const auto unixTicks = static_cast<std::int64_t>(ticks.QuadPart - windowsToUnixEpoch);
    CaptureTimestamp result;
    result.value = std::chrono::system_clock::time_point{
        std::chrono::duration_cast<std::chrono::system_clock::duration>(
            std::chrono::duration<std::int64_t, std::ratio<1, 10000000>>(unixTicks))};
    result.raw = "windows-property-filetime:" + std::to_string(ticks.QuadPart);
    result.source = source;
    result.zoneStatus = ZoneStatus::Unknown;
    result.confidence = confidence;
    return result;
}

} // namespace

void WindowsShellMetadataProvider::enrich(MediaFile& file, const std::stop_token stopToken) const {
    if (stopToken.stop_requested() || file.sourcePath.empty() || !hasPlausibleSignature(file)) return;
    const ComApartment apartment;
    if (!apartment.usable()) return;

    PropertyStore propertyStore;
    const auto absolutePath = std::filesystem::absolute(file.sourcePath).wstring();
    if (FAILED(SHGetPropertyStoreFromParsingName(absolutePath.c_str(), nullptr, GPS_BESTEFFORT,
        IID_PPV_ARGS(propertyStore.put())))) {
        return;
    }
    IPropertyStore* const store = propertyStore.get();
    if (stopToken.stop_requested()) return;

    file.cameraMake = propertyString(store, PKEY_Photo_CameraManufacturer);
    file.cameraModel = propertyString(store, PKEY_Photo_CameraModel);
    file.width = propertyUInt32(store, PKEY_Image_HorizontalSize);
    file.height = propertyUInt32(store, PKEY_Image_VerticalSize);
    if (!file.width) file.width = propertyUInt32(store, PKEY_Video_FrameWidth);
    if (!file.height) file.height = propertyUInt32(store, PKEY_Video_FrameHeight);
    file.duration100ns = propertyUInt64(store, PKEY_Media_Duration);
    if (const auto encodedRate = propertyUInt32(store, PKEY_Video_FrameRate)) {
        // Windows stores frame rate multiplied by 1000.
        file.frameRate = static_cast<double>(*encodedRate) / 1000.0;
    }
    file.codec = propertyString(store, PKEY_Video_Compression);

    if (const auto taken = propertyTimestamp(
            store, PKEY_Photo_DateTaken, TimeSource::ExifDateTimeOriginal, 0.95)) {
        file.captureTime = taken;
    } else if (const auto encoded = propertyTimestamp(
                   store, PKEY_Media_DateEncoded, TimeSource::ContainerCreationTime, 0.85)) {
        file.captureTime = encoded;
    }
}

} // namespace cardingest
