#include "cardingest/planner/import_planner.hpp"

#include <algorithm>
#include <chrono>
#include <format>
#include <system_error>

namespace cardingest {
namespace {

bool sameSourcePath(const KnownFileRecord& known, const VolumeInfo& volume, const MediaFile& file) {
    return known.source.deviceId == volume.stableId &&
           known.source.relativePath.lexically_normal() == file.relativePath.lexically_normal();
}

bool sameHash(const KnownFileRecord& known, const MediaFile& file) {
    return known.contentHash && file.contentHash && *known.contentHash == *file.contentHash &&
           known.source.size == file.size;
}

std::filesystem::path collisionSafePath(
    const std::filesystem::path& desired,
    const MediaFile& file,
    std::span<const KnownFileRecord> knownFiles) {
    const auto parent = desired.parent_path();
    const auto stem = desired.stem().wstring();
    const auto extension = desired.extension().wstring();
    std::wstring suffix = L"_conflict";
    if (file.contentHash && !file.contentHash->empty()) {
        const auto prefixLength = std::min<std::size_t>(8, file.contentHash->size());
        suffix = L"_" + std::wstring(file.contentHash->begin(), file.contentHash->begin() +
            static_cast<std::ptrdiff_t>(prefixLength));
    }

    for (int index = 0; index < 10'000; ++index) {
        const auto counter = index == 0 ? std::wstring{} : L"_" + std::to_wstring(index);
        const auto candidate = parent / (stem + suffix + counter + extension);
        std::error_code error;
        const bool existsOnDisk = std::filesystem::exists(candidate, error);
        const bool existsInCatalog = std::ranges::any_of(knownFiles, [&](const KnownFileRecord& known) {
            return known.destinationPath.lexically_normal() == candidate.lexically_normal();
        });
        if (!existsOnDisk && !existsInCatalog) return candidate;
    }
    throw std::runtime_error("Unable to allocate a collision-safe destination name");
}

std::filesystem::path normalizedFilename(
    const MediaFile& file,
    const DeviceClassification& classification) {
    auto instant = std::chrono::system_clock::now();
    if (file.captureTime && file.captureTime->value.time_since_epoch().count() != 0) {
        instant = file.captureTime->value;
    }
    const auto day = std::chrono::floor<std::chrono::days>(instant);
    const std::chrono::year_month_day date{day};
    const std::chrono::hh_mm_ss time{std::chrono::floor<std::chrono::seconds>(instant - day)};
    const auto group = file.assetGroupId.empty() ? file.relativePath.stem().generic_string() : file.assetGroupId;
    std::uint64_t hash = 14695981039346656037ULL;
    for (const unsigned char byte : group) {
        hash ^= byte;
        hash *= 1099511628211ULL;
    }
    const auto model = DirectoryTemplate::sanitizeComponent(
        file.cameraModel.empty() ? classification.model : file.cameraModel);
    const auto stem = std::format("{:04}{:02}{:02}_{:02}{:02}{:02}_{}_{:06x}",
        static_cast<int>(date.year()), static_cast<unsigned>(date.month()),
        static_cast<unsigned>(date.day()), time.hours().count(), time.minutes().count(),
        time.seconds().count(), model, hash & 0xFFFFFFULL);
    auto result = std::filesystem::path(DirectoryTemplate::sanitizeComponent(stem));
    result += file.relativePath.extension().native();
    return result;
}

} // namespace

ImportPlanner::ImportPlanner(DirectoryTemplate directoryTemplate, const bool normalizedNaming)
    : directoryTemplate_(std::move(directoryTemplate)), normalizedNaming_(normalizedNaming) {}

std::vector<ImportPlanEntry> ImportPlanner::plan(
    const VolumeInfo& volume,
    const DeviceClassification& classification,
    const std::span<const MediaFile> files,
    const std::filesystem::path& destinationRoot,
    const std::span<const KnownFileRecord> knownFiles) const {
    std::vector<ImportPlanEntry> result;
    result.reserve(files.size());

    for (const auto& file : files) {
        ImportPlanEntry entry;
        entry.source = file;
        const MediaFile* directoryBasis = &file;
        if (file.mediaType == MediaType::Sidecar && !file.assetGroupId.empty()) {
            const auto primary = std::ranges::find_if(files, [&](const MediaFile& candidate) {
                return candidate.assetGroupId == file.assetGroupId &&
                       candidate.mediaType != MediaType::Sidecar &&
                       candidate.mediaType != MediaType::Unknown;
            });
            if (primary != files.end()) directoryBasis = &*primary;
        }
        entry.destinationPath = destinationRoot / directoryTemplate_.expand(*directoryBasis, classification) /
            (normalizedNaming_ ? normalizedFilename(file, classification) : file.relativePath.filename());

        const auto sameSource = std::ranges::find_if(knownFiles, [&](const KnownFileRecord& known) {
            return sameSourcePath(known, volume, file);
        });
        const auto sameContent = std::ranges::find_if(knownFiles, [&](const KnownFileRecord& known) {
            return sameHash(known, file);
        });

        if (sameSource != knownFiles.end() && sameSource->state != CopyState::Committed) {
            entry.disposition = ImportDisposition::Partial;
            entry.destinationPath = sameSource->destinationPath;
            entry.reason = "A previous copy of this source file did not commit";
        } else if (sameContent != knownFiles.end()) {
            entry.destinationPath = sameContent->destinationPath;
            const bool sameName = sameContent->source.relativePath.filename() == file.relativePath.filename();
            entry.disposition = sameName ? ImportDisposition::ExactDuplicate : ImportDisposition::MovedDuplicate;
            entry.reason = "A committed file with the same full content hash already exists";
        } else if (sameSource != knownFiles.end()) {
            entry.disposition = ImportDisposition::ChangedSource;
            entry.reason = "The same source path was imported before but its content identity changed";
            std::error_code error;
            if (std::filesystem::exists(entry.destinationPath, error)) {
                entry.destinationPath = collisionSafePath(entry.destinationPath, file, knownFiles);
            }
        } else {
            std::error_code error;
            const bool pathOnDisk = std::filesystem::exists(entry.destinationPath, error);
            const bool pathInCatalog = std::ranges::any_of(knownFiles, [&](const KnownFileRecord& known) {
                return known.destinationPath.lexically_normal() == entry.destinationPath.lexically_normal();
            });
            if (pathOnDisk || pathInCatalog) {
                entry.disposition = ImportDisposition::NameCollision;
                entry.reason = "The desired name is occupied by unconfirmed content";
                entry.destinationPath = collisionSafePath(entry.destinationPath, file, knownFiles);
            } else {
                entry.disposition = ImportDisposition::New;
                entry.reason = "No matching committed content was found";
            }
        }
        result.push_back(std::move(entry));
    }
    return result;
}

} // namespace cardingest
