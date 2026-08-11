#pragma once

#include "cardingest/domain/types.hpp"

#include <functional>
#include <memory>
#include <mutex>
#include <stop_token>

namespace cardingest {

class ITransferEngine;

class ImportControl {
public:
    void pause();
    void resume();
    void cancel();
    [[nodiscard]] bool paused() const noexcept;
    [[nodiscard]] bool cancelled() const noexcept;

private:
    friend class ImportService;
    void attach(ITransferEngine& engine);
    void detach();
    mutable std::mutex mutex_;
    ITransferEngine* engine_{nullptr};
    bool paused_{false};
    bool cancelled_{false};
};

enum class ImportPhase { Recovering, Scanning, Hashing, Planning, Copying, Verifying, Complete };

struct ImportEvent {
    ImportPhase phase{ImportPhase::Scanning};
    std::filesystem::path relativePath;
    std::uint64_t completed{0};
    std::uint64_t total{0};
    std::uint64_t fileCompleted{0};
    std::uint64_t fileTotal{0};
    double bytesPerSecond{0.0};
    double averageBytesPerSecond{0.0};
    double etaSeconds{0.0};
    std::string message;
};

struct ImportPreview {
    std::filesystem::path sourceRoot;
    std::filesystem::path destinationRoot;
    std::vector<std::filesystem::path> includedDirectories;
    std::string projectName;
    VolumeInfo volume;
    DeviceClassification classification;
    std::vector<MediaFile> files;
    std::vector<ImportPlanEntry> plan;
    std::size_t newFiles{0};
    std::size_t duplicates{0};
    std::size_t conflicts{0};
    std::uint64_t transferBytes{0};
};

struct ImportRequest {
    std::filesystem::path sourceRoot;
    std::filesystem::path destinationRoot;
    VerificationMode verificationMode{VerificationMode::Strict};
    std::shared_ptr<ImportControl> control;
    std::shared_ptr<const ImportPreview> preview;
    std::vector<std::filesystem::path> includedDirectories;
    std::string projectName;
};

struct ImportSummary {
    std::int64_t sessionId{0};
    VolumeInfo volume;
    DeviceClassification classification;
    std::size_t discovered{0};
    std::size_t imported{0};
    std::size_t skipped{0};
    std::uint64_t bytesImported{0};
    std::filesystem::path manifestPath;
    std::filesystem::path checksumPath;
};

using ImportEventHandler = std::function<void(const ImportEvent&)>;

class ImportService {
public:
    [[nodiscard]] ImportPreview analyze(
        const ImportRequest& request,
        std::stop_token stopToken,
        ImportEventHandler eventHandler = {}) const;
    ImportSummary run(
        const ImportRequest& request,
        std::stop_token stopToken,
        ImportEventHandler eventHandler = {}) const;
};

} // namespace cardingest
