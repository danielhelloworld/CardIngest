#pragma once

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace cardingest {

enum class MediaType {
    Photo,
    RawPhoto,
    Video,
    Audio,
    Sidecar,
    Unknown
};

enum class DeviceCategory {
    Camera,
    ActionCamera,
    Drone,
    AudioRecorder,
    GenericMedia,
    Unknown
};

enum class TimeSource {
    ExifDateTimeOriginal,
    ExifCreateDate,
    ContainerCreationTime,
    VendorMetadata,
    FileCreationTime,
    FileModificationTime,
    Unknown
};

enum class ZoneStatus {
    ExplicitOffset,
    DeviceDefault,
    Unknown
};

enum class CopyState {
    Discovered,
    Planned,
    Copying,
    SourceHashed,
    DestinationVerifying,
    Verified,
    Committed,
    Paused,
    Cancelled,
    Failed
};

enum class ImportDisposition {
    New,
    ExactDuplicate,
    NameCollision,
    MovedDuplicate,
    ChangedSource,
    Partial,
    Verified,
    Failed
};

enum class VerificationMode {
    Fast,
    Strict
};

enum class ProcessingJobState {
    Queued,
    Running,
    Completed,
    Cancelled,
    Failed
};

enum class DeviceEventType {
    Arrived,
    RemovalPending,
    Removed,
    TopologyChanged
};

struct CaptureTimestamp {
    std::chrono::system_clock::time_point value{};
    std::string raw;
    TimeSource source{TimeSource::Unknown};
    ZoneStatus zoneStatus{ZoneStatus::Unknown};
    double confidence{0.0};
    std::optional<std::chrono::system_clock::time_point> normalizedUtc;
};

struct VolumeInfo {
    std::filesystem::path rootPath;
    std::string stableId;
    std::string label;
    std::string fileSystem;
    std::string busType;
    std::string deviceInstanceId;
    std::string hardwareId;
    std::string deviceManufacturer;
    std::string deviceProduct;
    std::uint64_t capacityBytes{0};
    std::uint64_t freeBytes{0};
    bool removable{false};
};

struct DeviceEvent {
    DeviceEventType type{DeviceEventType::TopologyChanged};
    VolumeInfo volume;
};

struct MediaFile {
    std::filesystem::path sourcePath;
    std::filesystem::path relativePath;
    std::uint64_t size{0};
    std::filesystem::file_time_type modifiedAt{};
    MediaType mediaType{MediaType::Unknown};
    std::optional<CaptureTimestamp> captureTime;
    std::string cameraMake;
    std::string cameraModel;
    std::string codec;
    std::optional<std::uint32_t> width;
    std::optional<std::uint32_t> height;
    std::optional<std::uint64_t> duration100ns;
    std::optional<double> frameRate;
    std::string assetGroupId;
    std::optional<std::string> contentHash;
};

struct ClassificationEvidence {
    std::string ruleId;
    std::string description;
    int score{0};
};

struct DeviceClassification {
    DeviceCategory category{DeviceCategory::Unknown};
    std::string manufacturer;
    std::string model;
    int score{0};
    double confidence{0.0};
    std::vector<ClassificationEvidence> evidence;
};

struct SourceIdentity {
    std::string deviceId;
    std::filesystem::path relativePath;
    std::uint64_t size{0};
    std::int64_t modifiedTicks{0};
    std::optional<std::string> contentHash;
};

struct KnownFileRecord {
    SourceIdentity source;
    std::filesystem::path destinationPath;
    std::optional<std::string> contentHash;
    CopyState state{CopyState::Committed};
};

struct ImportPlanEntry {
    MediaFile source;
    std::filesystem::path destinationPath;
    ImportDisposition disposition{ImportDisposition::New};
    std::string reason;
};

struct TransferResult {
    std::filesystem::path destinationPath;
    std::filesystem::path temporaryPath;
    std::uint64_t bytesCopied{0};
    std::string sourceHash;
    std::optional<std::string> destinationHash;
    VerificationMode verificationMode{VerificationMode::Strict};
    CopyState finalState{CopyState::Discovered};
};

struct TransferEvent {
    CopyState state{CopyState::Discovered};
    std::filesystem::path destinationPath;
    std::filesystem::path temporaryPath;
    std::uint64_t completedBytes{0};
    std::uint64_t totalBytes{0};
};

struct CopyJobRecord {
    std::int64_t jobId{0};
    SourceIdentity source;
    std::filesystem::path destinationPath;
    std::filesystem::path temporaryPath;
    CopyState state{CopyState::Discovered};
    std::uint64_t completedBytes{0};
    std::string errorCode;
    std::string errorDetail;
};

struct ImportSessionRecord {
    std::int64_t sessionId{0};
    std::string deviceId;
    std::filesystem::path destinationRoot;
    std::string startedUtc;
    std::string completedUtc;
    std::string state;
    std::uint64_t fileCount{0};
    std::uint64_t importedFileCount{0};
    std::uint64_t completedBytes{0};
    std::string projectName;
};

struct ProjectRecord {
    std::int64_t projectId{0};
    std::string name;
    std::filesystem::path rootPath;
    std::string state{"ACTIVE"};
    std::string createdUtc;
    std::string updatedUtc;
    std::uint64_t sessionCount{0};
    std::uint64_t importedFiles{0};
    std::uint64_t importedBytes{0};
};

struct DeviceProfileRecord {
    std::string deviceId;
    DeviceCategory category{DeviceCategory::Unknown};
    std::string manufacturer;
    std::string model;
    std::string timezoneId;
    bool userConfirmed{false};
};

struct ProcessingJobRecord {
    std::int64_t jobId{0};
    std::optional<std::int64_t> sessionId;
    std::string pluginId;
    std::filesystem::path inputPath;
    std::filesystem::path outputPath;
    ProcessingJobState state{ProcessingJobState::Queued};
    double progress{0.0};
    std::uint64_t expectedDuration100ns{0};
    std::string errorDetail;
    std::string createdUtc;
    std::string updatedUtc;
};

} // namespace cardingest
