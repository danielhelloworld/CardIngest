#include "cardingest/scanner/media_scanner.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <system_error>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#endif

namespace cardingest {
namespace {

std::string lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](const unsigned char character) {
        return static_cast<char>(std::tolower(character));
    });
    return value;
}

std::string groupKeyFor(const std::filesystem::path& relativePath) {
    auto stem = lower(relativePath.stem().string());
    const auto parent = lower(relativePath.parent_path().generic_string());
    return parent + "/" + stem;
}

std::chrono::system_clock::time_point toSystemClock(const std::filesystem::file_time_type value) {
    const auto fileNow = std::filesystem::file_time_type::clock::now();
    const auto systemNow = std::chrono::system_clock::now();
    return std::chrono::time_point_cast<std::chrono::system_clock::duration>(
        value - fileNow + systemNow);
}

std::optional<CaptureTimestamp> fileCreationTimestamp(const std::filesystem::path& path) {
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA attributes{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attributes)) return std::nullopt;
    ULARGE_INTEGER ticks{};
    ticks.LowPart = attributes.ftCreationTime.dwLowDateTime;
    ticks.HighPart = attributes.ftCreationTime.dwHighDateTime;
    constexpr std::uint64_t windowsToUnixEpoch = 116444736000000000ULL;
    if (ticks.QuadPart < windowsToUnixEpoch) return std::nullopt;
    const auto unixTicks = static_cast<std::int64_t>(ticks.QuadPart - windowsToUnixEpoch);
    CaptureTimestamp timestamp;
    timestamp.value = std::chrono::system_clock::time_point{
        std::chrono::duration_cast<std::chrono::system_clock::duration>(
            std::chrono::duration<std::int64_t, std::ratio<1, 10000000>>(unixTicks))};
    timestamp.raw = "filesystem:creation_time:" + std::to_string(ticks.QuadPart);
    timestamp.source = TimeSource::FileCreationTime;
    timestamp.zoneStatus = ZoneStatus::Unknown;
    timestamp.confidence = 0.35;
    return timestamp;
#else
    (void)path;
    return std::nullopt;
#endif
}

} // namespace

FilesystemMediaScanner::FilesystemMediaScanner(std::shared_ptr<const IMetadataProvider> metadataProvider)
    : metadataProvider_(std::move(metadataProvider)) {}

MediaType FilesystemMediaScanner::mediaTypeForExtension(std::string extension) {
    extension = lower(std::move(extension));
    if (!extension.empty() && extension.front() == '.') extension.erase(extension.begin());

    static const std::map<std::string, MediaType> types{
        {"jpg", MediaType::Photo}, {"jpeg", MediaType::Photo}, {"heic", MediaType::Photo},
        {"png", MediaType::Photo}, {"tif", MediaType::Photo}, {"tiff", MediaType::Photo},
        {"cr2", MediaType::RawPhoto}, {"cr3", MediaType::RawPhoto}, {"nef", MediaType::RawPhoto},
        {"arw", MediaType::RawPhoto}, {"dng", MediaType::RawPhoto}, {"raf", MediaType::RawPhoto},
        {"orf", MediaType::RawPhoto}, {"rw2", MediaType::RawPhoto},
        {"mp4", MediaType::Video}, {"mov", MediaType::Video}, {"mxf", MediaType::Video},
        {"mts", MediaType::Video}, {"m2ts", MediaType::Video}, {"avi", MediaType::Video},
        {"wav", MediaType::Audio}, {"mp3", MediaType::Audio}, {"aac", MediaType::Audio},
        {"flac", MediaType::Audio}, {"bwf", MediaType::Audio},
        {"lrv", MediaType::Sidecar}, {"thm", MediaType::Sidecar}, {"xmp", MediaType::Sidecar},
        {"srt", MediaType::Sidecar}, {"xml", MediaType::Sidecar}, {"json", MediaType::Sidecar}
    };

    const auto found = types.find(extension);
    return found == types.end() ? MediaType::Unknown : found->second;
}

std::vector<MediaFile> FilesystemMediaScanner::scan(
    const std::filesystem::path& root,
    const std::stop_token stopToken) const {
    std::vector<MediaFile> files;
    std::error_code error;
    if (!std::filesystem::is_directory(root, error)) return files;

    const std::filesystem::recursive_directory_iterator end;
    std::filesystem::recursive_directory_iterator iterator(
        root,
        std::filesystem::directory_options::skip_permission_denied,
        error);

    while (iterator != end && !stopToken.stop_requested()) {
        const auto entry = *iterator;
        iterator.increment(error);
        if (error) {
            error.clear();
            continue;
        }
        if (!entry.is_regular_file(error)) continue;

        const auto type = mediaTypeForExtension(entry.path().extension().string());
        if (type == MediaType::Unknown) continue;

        MediaFile file;
        file.sourcePath = entry.path();
        file.relativePath = std::filesystem::relative(entry.path(), root, error);
        if (error) {
            error.clear();
            file.relativePath = entry.path().filename();
        }
        file.size = entry.file_size(error);
        if (error) {
            error.clear();
            file.size = 0;
        }
        file.modifiedAt = entry.last_write_time(error);
        if (error) error.clear();
        file.mediaType = type;
        file.assetGroupId = groupKeyFor(file.relativePath);

        if (metadataProvider_) metadataProvider_->enrich(file, stopToken);
        if (!file.captureTime.has_value()) {
            file.captureTime = fileCreationTimestamp(file.sourcePath);
            if (!file.captureTime) {
                CaptureTimestamp fallback;
                fallback.value = toSystemClock(file.modifiedAt);
                fallback.raw = "filesystem:last_write_time";
                fallback.source = TimeSource::FileModificationTime;
                fallback.zoneStatus = ZoneStatus::Unknown;
                fallback.confidence = 0.25;
                file.captureTime = fallback;
            }
        }
        files.push_back(std::move(file));
    }

    std::sort(files.begin(), files.end(), [](const MediaFile& left, const MediaFile& right) {
        return left.relativePath.generic_string() < right.relativePath.generic_string();
    });
    return files;
}

} // namespace cardingest
