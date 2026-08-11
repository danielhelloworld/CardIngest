#pragma once

#include "cardingest/domain/types.hpp"

#include <functional>
#include <memory>
#include <span>
#include <stop_token>

namespace cardingest {

class IDeviceMonitor {
public:
    using EventHandler = std::function<void(const DeviceEvent&)>;
    virtual ~IDeviceMonitor() = default;
    virtual std::vector<VolumeInfo> enumerate() const = 0;
    virtual void setEventHandler(EventHandler handler) = 0;
    virtual void start() = 0;
    virtual void stop() = 0;
};

class IVolumeInspector {
public:
    virtual ~IVolumeInspector() = default;
    virtual std::optional<VolumeInfo> inspect(const std::filesystem::path& root) const = 0;
};

class IMetadataProvider {
public:
    virtual ~IMetadataProvider() = default;
    virtual void enrich(MediaFile& file, std::stop_token stopToken) const = 0;
};

class IMediaScanner {
public:
    virtual ~IMediaScanner() = default;
    virtual std::vector<MediaFile> scan(
        const std::filesystem::path& root,
        std::stop_token stopToken) const = 0;
};

class IDeviceClassifier {
public:
    virtual ~IDeviceClassifier() = default;
    virtual DeviceClassification classify(
        const VolumeInfo& volume,
        std::span<const MediaFile> files) const = 0;
};

class IHashProvider {
public:
    virtual ~IHashProvider() = default;
    virtual std::string algorithm() const = 0;
    class IncrementalHasher {
    public:
        virtual ~IncrementalHasher() = default;
        virtual void update(std::span<const std::uint8_t> data) = 0;
        virtual std::string finalize() = 0;
    };
    virtual std::unique_ptr<IncrementalHasher> createIncremental() const = 0;
    virtual std::string hashFile(
        const std::filesystem::path& path,
        std::stop_token stopToken) const = 0;
};

class ICatalogRepository {
public:
    virtual ~ICatalogRepository() = default;
    virtual std::vector<KnownFileRecord> filesForDevice(const std::string& deviceId) const = 0;
    virtual std::optional<KnownFileRecord> findByHash(
        const std::string& algorithm,
        const std::string& hash,
        std::uint64_t size) const = 0;
};

class IImportPlanner {
public:
    virtual ~IImportPlanner() = default;
    virtual std::vector<ImportPlanEntry> plan(
        const VolumeInfo& volume,
        const DeviceClassification& classification,
        std::span<const MediaFile> files,
        const std::filesystem::path& destinationRoot,
        std::span<const KnownFileRecord> knownFiles) const = 0;
};

using TransferProgress = std::function<void(std::uint64_t completed, std::uint64_t total)>;
using TransferObserver = std::function<void(const TransferEvent& event)>;

class ITransferEngine {
public:
    virtual ~ITransferEngine() = default;
    virtual TransferResult transfer(
        const ImportPlanEntry& entry,
        std::stop_token stopToken,
        TransferProgress progress) = 0;
    virtual void setObserver(TransferObserver observer) = 0;
    virtual void pause() = 0;
    virtual void resume() = 0;
    virtual void cancel() = 0;
};

} // namespace cardingest
