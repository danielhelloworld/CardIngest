#pragma once

#include "cardingest/catalog/sqlite_catalog.hpp"

#include <atomic>
#include <functional>
#include <memory>
#include <span>
#include <stop_token>

namespace cardingest {

struct ProcessingPluginConfig {
    std::filesystem::path ffmpegExecutable;
    std::filesystem::path gyroflowExecutable;
    std::filesystem::path gyroflowPreset;
    std::string proxyVideoCodec{"libx264"};
    std::string proxyPreset{"veryfast"};
    int proxyHeight{1080};
    int proxyCrf{23};
    std::string gyroflowCodec{"H.264/AVC"};
    bool gyroflowUseGpu{true};
};

struct ProcessingSelection {
    bool proxy{false};
    bool gyroflow{false};
    std::vector<std::filesystem::path> sourceFiles;
    std::vector<std::filesystem::path> sourceDirectories;
};

struct ProcessingEvent {
    std::int64_t jobId{0};
    std::string pluginId;
    std::filesystem::path inputPath;
    ProcessingJobState state{ProcessingJobState::Queued};
    double progress{0.0};
    std::string message;
};

using ProcessingEventHandler = std::function<void(const ProcessingEvent&)>;

class IProcessingPlugin {
public:
    virtual ~IProcessingPlugin() = default;
    [[nodiscard]] virtual std::string id() const = 0;
    [[nodiscard]] virtual std::filesystem::path discoverExecutable(
        const ProcessingPluginConfig& config) const = 0;
    [[nodiscard]] virtual std::vector<std::wstring> arguments(
        const ProcessingJobRecord& job,
        const std::filesystem::path& temporaryOutput,
        const ProcessingPluginConfig& config) const = 0;
    [[nodiscard]] virtual double parseProgress(
        std::string_view output,
        std::uint64_t expectedDuration100ns,
        double previous) const = 0;
};

class ProcessingPipeline {
public:
    explicit ProcessingPipeline(ProcessingPluginConfig config = {});

    [[nodiscard]] static bool selectionMatches(
        const std::filesystem::path& sourceRoot,
        const std::filesystem::path& sourcePath,
        const ProcessingSelection& selection);
    [[nodiscard]] static std::filesystem::path outputPath(
        const std::filesystem::path& libraryRoot,
        const std::filesystem::path& importedPath,
        std::string_view pluginId);

    std::size_t enqueue(
        SQLiteCatalog& catalog,
        std::int64_t sessionId,
        const std::filesystem::path& sourceRoot,
        const std::filesystem::path& libraryRoot,
        std::span<const ImportPlanEntry> plan,
        const ProcessingSelection& selection) const;
    void runQueued(
        SQLiteCatalog& catalog,
        std::stop_token stopToken,
        ProcessingEventHandler handler = {}) const;

    [[nodiscard]] std::filesystem::path ffmpegExecutable() const;
    [[nodiscard]] std::filesystem::path gyroflowExecutable() const;

private:
    const IProcessingPlugin& plugin(std::string_view id) const;
    ProcessingPluginConfig config_;
    std::vector<std::unique_ptr<IProcessingPlugin>> plugins_;
};

} // namespace cardingest
