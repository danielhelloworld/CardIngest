#pragma once

#include "cardingest/domain/interfaces.hpp"

#include <memory>
#include <span>

namespace cardingest {

class SQLiteCatalog final : public ICatalogRepository {
public:
    explicit SQLiteCatalog(
        std::filesystem::path databasePath,
        std::filesystem::path migrationsDirectory = {});
    ~SQLiteCatalog() override;

    SQLiteCatalog(const SQLiteCatalog&) = delete;
    SQLiteCatalog& operator=(const SQLiteCatalog&) = delete;
    SQLiteCatalog(SQLiteCatalog&&) noexcept;
    SQLiteCatalog& operator=(SQLiteCatalog&&) noexcept;

    std::vector<KnownFileRecord> filesForDevice(const std::string& deviceId) const override;
    std::optional<KnownFileRecord> findByHash(
        const std::string& algorithm,
        const std::string& hash,
        std::uint64_t size) const override;

    void recordCommittedFile(const KnownFileRecord& record, const std::string& algorithm);
    std::int64_t beginImportSession(
        const VolumeInfo& volume,
        const DeviceClassification& classification,
        const std::filesystem::path& destinationRoot,
        const std::string& projectName = {},
        const std::filesystem::path& projectRoot = {});
    void completeImportSession(std::int64_t sessionId, std::string state);
    void updateImportSessionStats(
        std::int64_t sessionId,
        std::size_t discovered,
        std::size_t imported,
        std::size_t skipped,
        std::uint64_t importedBytes);
    void recordMediaInventory(
        std::int64_t sessionId,
        const std::string& deviceId,
        std::span<const MediaFile> files);
    void recordDuplicate(
        std::int64_t sessionId,
        const SourceIdentity& source,
        const SourceIdentity& canonical,
        std::string kind);
    [[nodiscard]] std::optional<std::string> importSessionState(std::int64_t sessionId) const;
    [[nodiscard]] std::vector<ImportSessionRecord> recentImportSessions(std::size_t limit = 100) const;
    std::int64_t ensureProject(const std::string& name, const std::filesystem::path& rootPath);
    [[nodiscard]] std::vector<ProjectRecord> projects(bool includeArchived = false) const;
    void assignImportSessionProject(
        std::int64_t sessionId,
        std::optional<std::int64_t> projectId);
    void updateProjectState(
        std::int64_t projectId,
        std::string state,
        const std::filesystem::path& rootPath);
    [[nodiscard]] std::string defaultDirectoryTemplate() const;
    void setDefaultDirectoryTemplate(std::string pattern);
    [[nodiscard]] std::optional<DeviceProfileRecord> deviceProfile(const std::string& deviceId) const;
    void confirmDeviceProfile(const DeviceProfileRecord& profile);
    [[nodiscard]] std::optional<std::string> setting(const std::string& key) const;
    void setSetting(std::string key, std::string value);
    std::int64_t beginCopyJob(
        const SourceIdentity& source,
        const std::filesystem::path& destinationPath,
        std::optional<std::int64_t> sessionId = std::nullopt);
    void updateCopyJob(
        std::int64_t jobId,
        CopyState state,
        std::uint64_t completedBytes,
        const std::filesystem::path& temporaryPath = {},
        std::string errorCode = {},
        std::string errorDetail = {});
    void commitCopyJob(
        std::int64_t jobId,
        const std::string& algorithm,
        const std::string& contentHash,
        std::uint64_t fileSize,
        bool destinationHashVerified);
    [[nodiscard]] std::vector<CopyJobRecord> incompleteCopyJobs(
        std::optional<std::string> deviceId = std::nullopt) const;
    std::int64_t enqueueProcessingJob(
        std::optional<std::int64_t> sessionId,
        std::string pluginId,
        const std::filesystem::path& inputPath,
        const std::filesystem::path& outputPath,
        std::uint64_t expectedDuration100ns = 0);
    [[nodiscard]] std::vector<ProcessingJobRecord> processingJobs(std::size_t limit = 100) const;
    [[nodiscard]] std::optional<ProcessingJobRecord> nextQueuedProcessingJob() const;
    void updateProcessingJob(
        std::int64_t jobId,
        ProcessingJobState state,
        double progress,
        std::string errorDetail = {});
    void retryProcessingJob(std::int64_t jobId);

    [[nodiscard]] int schemaVersion() const;
    [[nodiscard]] std::string journalMode() const;
    [[nodiscard]] int sqliteVersionNumber() const noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace cardingest
