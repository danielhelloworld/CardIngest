#include "cardingest/recovery/recovery_manager.hpp"

#include <system_error>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#endif

namespace cardingest {
namespace {

bool atomicCommit(const std::filesystem::path& temporary, const std::filesystem::path& destination) {
#ifdef _WIN32
    return MoveFileExW(temporary.c_str(), destination.c_str(), MOVEFILE_WRITE_THROUGH) != FALSE;
#else
    std::error_code error;
    std::filesystem::rename(temporary, destination, error);
    return !error;
#endif
}

} // namespace

RecoveryManager::RecoveryManager(
    SQLiteCatalog& catalog,
    std::shared_ptr<const IHashProvider> hashProvider)
    : catalog_(catalog), hashProvider_(std::move(hashProvider)) {
    if (!hashProvider_) throw std::invalid_argument("Recovery manager requires a hash provider");
}

std::vector<RecoveryResult> RecoveryManager::reconcile(
    const std::filesystem::path& sourceRoot,
    const std::stop_token stopToken,
    std::optional<std::string> deviceId) {
    std::vector<RecoveryResult> results;
    for (const auto& job : catalog_.incompleteCopyJobs(std::move(deviceId))) {
        if (stopToken.stop_requested()) break;
        results.push_back(reconcileOne(job, sourceRoot, stopToken));
    }
    return results;
}

RecoveryResult RecoveryManager::reconcileOne(
    const CopyJobRecord& job,
    const std::filesystem::path& sourceRoot,
    const std::stop_token stopToken) {
    RecoveryResult result;
    result.jobId = job.jobId;
    const auto sourcePath = sourceRoot / job.source.relativePath;
    std::error_code error;
    const bool sourceAvailable = std::filesystem::is_regular_file(sourcePath, error);

    std::optional<std::string> expectedHash = job.source.contentHash;
    if (!expectedHash && sourceAvailable) {
        expectedHash = hashProvider_->hashFile(sourcePath, stopToken);
    }

    if (std::filesystem::is_regular_file(job.destinationPath, error)) {
        const auto size = std::filesystem::file_size(job.destinationPath, error);
        if (!error && size == job.source.size && expectedHash &&
            hashProvider_->hashFile(job.destinationPath, stopToken) == *expectedHash) {
            catalog_.commitCopyJob(job.jobId, hashProvider_->algorithm(), *expectedHash, size, true);
            result.disposition = RecoveryDisposition::CommittedExistingDestination;
            result.detail = "Existing destination passed independent hash verification";
        } else {
            result.disposition = RecoveryDisposition::DestinationConflict;
            result.detail = "Destination is occupied by content that cannot be verified for this job";
        }
        return result;
    }

    if (!job.temporaryPath.empty() && std::filesystem::is_regular_file(job.temporaryPath, error)) {
        const auto partialSize = std::filesystem::file_size(job.temporaryPath, error);
        if (error || partialSize > job.source.size) {
            result.disposition = RecoveryDisposition::CorruptPartial;
            result.detail = "Partial file size is invalid";
            return result;
        }
        if (partialSize == job.source.size && expectedHash) {
            const auto partialHash = hashProvider_->hashFile(job.temporaryPath, stopToken);
            if (partialHash != *expectedHash) {
                result.disposition = RecoveryDisposition::CorruptPartial;
                result.detail = "Complete partial file failed full hash verification";
                return result;
            }
            std::filesystem::create_directories(job.destinationPath.parent_path(), error);
            if (error || !atomicCommit(job.temporaryPath, job.destinationPath)) {
                result.disposition = RecoveryDisposition::DestinationConflict;
                result.detail = "Verified partial could not be committed without overwrite";
                return result;
            }
            catalog_.commitCopyJob(job.jobId, hashProvider_->algorithm(), partialHash, partialSize, true);
            result.disposition = RecoveryDisposition::CommittedVerifiedPartial;
            result.detail = "Complete partial file passed BLAKE3 and was committed atomically";
            return result;
        }
        result.disposition = sourceAvailable ? RecoveryDisposition::RestartRequired
                                             : RecoveryDisposition::SourceUnavailable;
        result.detail = sourceAvailable ? "Partial file is incomplete and requires a safe restart"
                                        : "Source device is unavailable for the incomplete partial";
        return result;
    }

    result.disposition = sourceAvailable ? RecoveryDisposition::RestartRequired
                                         : RecoveryDisposition::SourceUnavailable;
    result.detail = sourceAvailable ? "No recoverable partial exists; copy must restart"
                                    : "Source device is unavailable";
    return result;
}

} // namespace cardingest
