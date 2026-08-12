#include "cardingest/classifier/device_classifier.hpp"
#include "cardingest/application/import_service.hpp"
#include "cardingest/catalog/sqlite_catalog.hpp"
#include "cardingest/device/windows_device_monitor.hpp"
#include "cardingest/device/windows_volume_inspector.hpp"
#include "cardingest/metadata/windows_shell_metadata_provider.hpp"
#include "cardingest/planner/directory_template.hpp"
#include "cardingest/planner/import_planner.hpp"
#include "cardingest/recovery/recovery_manager.hpp"
#include "cardingest/scanner/media_scanner.hpp"
#include "cardingest/scheduler/import_scheduler.hpp"
#include "cardingest/transfer/copy_state_machine.hpp"
#include "cardingest/transfer/safe_transfer_engine.hpp"
#include "cardingest/verification/blake3_hash_provider.hpp"
#include "cardingest/processing/processing_pipeline.hpp"

#include <chrono>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

int failures = 0;

void expect(const bool condition, const std::string& description) {
    if (!condition) {
        ++failures;
        std::cerr << "FAILED: " << description << '\n';
    }
}

class TempDirectory {
public:
    TempDirectory() {
        const auto identifier = std::chrono::high_resolution_clock::now().time_since_epoch().count();
        path_ = std::filesystem::temp_directory_path() /
            ("cardingest-test-" + std::to_string(identifier));
        std::filesystem::create_directories(path_);
    }

    ~TempDirectory() {
        std::error_code error;
        if (path_.parent_path() == std::filesystem::temp_directory_path()) {
            std::filesystem::remove_all(path_, error);
        }
    }

    const std::filesystem::path& path() const { return path_; }

private:
    std::filesystem::path path_;
};

void writeFile(const std::filesystem::path& path, const std::string& contents) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary);
    stream << contents;
}

cardingest::MediaFile media(
    const std::string& relativePath,
    const cardingest::MediaType type,
    const std::string& hash = {}) {
    cardingest::MediaFile file;
    file.relativePath = relativePath;
    file.sourcePath = relativePath;
    file.mediaType = type;
    file.size = 100;
    file.modifiedAt = std::filesystem::file_time_type(std::filesystem::file_time_type::duration(123));
    if (!hash.empty()) file.contentHash = hash;
    file.captureTime = cardingest::CaptureTimestamp{
        std::chrono::sys_days{std::chrono::year{2026} / 8 / 9},
        "2026:08:09 12:00:00",
        cardingest::TimeSource::ExifDateTimeOriginal,
        cardingest::ZoneStatus::Unknown,
        0.9
    };
    return file;
}

void testClassifier() {
    cardingest::RuleBasedDeviceClassifier classifier;
    cardingest::VolumeInfo volume;
    volume.label = "GOPRO";
    const std::vector files{media("DCIM/100GOPRO/GX010001.MP4", cardingest::MediaType::Video)};
    const auto result = classifier.classify(volume, files);
    expect(result.category == cardingest::DeviceCategory::ActionCamera, "GoPro is an action camera");
    expect(result.manufacturer == "GoPro", "GoPro manufacturer is identified");
    expect(result.confidence >= 0.5, "GoPro confidence includes independent evidence");

    cardingest::VolumeInfo genericVolume;
    const std::vector genericFiles{media("DCIM/100MEDIA/IMG_0001.JPG", cardingest::MediaType::Photo)};
    const auto generic = classifier.classify(genericVolume, genericFiles);
    expect(generic.category == cardingest::DeviceCategory::GenericMedia, "DCIM fallback is generic media");
}

void testScannerAndGrouping() {
    TempDirectory temporary;
    writeFile(temporary.path() / "DCIM/100GOPRO/GX010001.MP4", "video");
    writeFile(temporary.path() / "DCIM/100GOPRO/GX010001.LRV", "proxy");
    writeFile(temporary.path() / "DCIM/100GOPRO/GX010001.THM", "thumb");
    writeFile(temporary.path() / "notes.txt", "ignored");

    cardingest::FilesystemMediaScanner scanner;
    const std::stop_source stopSource;
    const auto files = scanner.scan(temporary.path(), stopSource.get_token());
    expect(files.size() == 3, "Scanner includes media and sidecars but ignores unrelated files");
    expect(files[0].assetGroupId == files[1].assetGroupId && files[1].assetGroupId == files[2].assetGroupId,
        "MP4, LRV and THM share an asset group");
    expect(files[0].captureTime->zoneStatus == cardingest::ZoneStatus::Unknown,
        "Filesystem fallback does not invent a timezone");
    expect(files[0].captureTime->source == cardingest::TimeSource::FileCreationTime,
        "Scanner prefers file creation time before file modification time");
    expect(cardingest::FilesystemMediaScanner::mediaTypeForExtension(".CR3") == cardingest::MediaType::RawPhoto,
        "RAW extension matching is case-insensitive");

    const cardingest::FilesystemMediaScanner nativeMetadataScanner(
        std::make_shared<cardingest::WindowsShellMetadataProvider>());
    const auto enriched = nativeMetadataScanner.scan(temporary.path(), stopSource.get_token());
    expect(enriched.size() == 3, "Windows metadata provider degrades safely for unsupported media");
    expect(enriched.front().captureTime.has_value(),
        "Scanner retains a trustworthy filesystem fallback when native metadata is absent");
}

void testDirectoryTemplate() {
    auto file = media("DCIM/IMG_0001.JPG", cardingest::MediaType::Photo);
    file.cameraModel = "HERO:13";
    cardingest::DeviceClassification classification;
    classification.category = cardingest::DeviceCategory::ActionCamera;
    classification.model = "Fallback";

    const cardingest::DirectoryTemplate directoryTemplate;
    const auto result = directoryTemplate.expand(file, classification).generic_string();
    expect(result == "2026/2026-08-09/ActionCamera/HERO_13/Photo",
        "Directory variables expand and Windows-invalid characters are sanitized");
    const cardingest::DirectoryTemplate monthlyTemplate{"{year}/{month}/{day}/{source_folder}"};
    expect(monthlyTemplate.expand(file, classification).generic_string() == "2026/2026-08/09/DCIM",
        "Monthly, day and source-folder directory variables expand from capture context");
    expect(cardingest::DirectoryTemplate::sanitizeComponent("CON") == "_CON",
        "Windows reserved names are escaped");
    const auto longA = cardingest::DirectoryTemplate::sanitizeComponent(std::string(150, 'a'));
    const auto longB = cardingest::DirectoryTemplate::sanitizeComponent(std::string(149, 'a') + "b");
    expect(longA.size() <= 120 && longB.size() <= 120 && longA != longB,
        "Long components are bounded with deterministic collision-resistant suffixes");

    bool rejectedTraversal = false;
    try {
        const cardingest::DirectoryTemplate invalid{"../{year}"};
        (void)invalid;
    } catch (const std::invalid_argument&) {
        rejectedTraversal = true;
    }
    expect(rejectedTraversal, "Parent traversal is rejected");
}

void testPlanner() {
    TempDirectory destination;
    cardingest::VolumeInfo volume;
    volume.stableId = "volume-1";
    cardingest::DeviceClassification classification;
    classification.category = cardingest::DeviceCategory::Camera;
    classification.model = "Camera";
    cardingest::ImportPlanner planner;

    auto original = media("DCIM/IMG_0001.JPG", cardingest::MediaType::Photo, "aaaabbbb");
    cardingest::KnownFileRecord known;
    known.source = {"volume-1", "DCIM/OLD_NAME.JPG", 100, 123, std::string{"aaaabbbb"}};
    known.destinationPath = destination.path() / "previous.jpg";
    known.contentHash = "aaaabbbb";
    known.state = cardingest::CopyState::Committed;
    const std::vector knownFiles{known};
    const std::vector sourceFiles{original};
    const auto duplicatePlan = planner.plan(volume, classification, sourceFiles, destination.path(), knownFiles);
    expect(duplicatePlan[0].disposition == cardingest::ImportDisposition::MovedDuplicate,
        "Same content under a different source name is a moved duplicate");

    auto collision = media("DCIM/IMG_0002.JPG", cardingest::MediaType::Photo, "ccccdddd");
    const auto desiredDirectory = destination.path() / "2026/2026-08-09/Camera/Camera/Photo";
    writeFile(desiredDirectory / "IMG_0002.JPG", "different data");
    const std::vector collisionFiles{collision};
    const auto collisionPlan = planner.plan(volume, classification, collisionFiles, destination.path(), {});
    expect(collisionPlan[0].disposition == cardingest::ImportDisposition::NameCollision,
        "Occupied unconfirmed name is a collision");
    expect(collisionPlan[0].destinationPath.filename() == "IMG_0002_ccccdddd.JPG",
        "Collision name is deterministic and preserves the extension");

    auto primary = media("DCIM/GX010003.MP4", cardingest::MediaType::Video, "11112222");
    auto sidecar = media("DCIM/GX010003.LRV", cardingest::MediaType::Sidecar, "33334444");
    primary.assetGroupId = "dcim/gx010003";
    sidecar.assetGroupId = primary.assetGroupId;
    const std::vector groupedFiles{primary, sidecar};
    const auto groupedPlan = planner.plan(volume, classification, groupedFiles, destination.path(), {});
    expect(groupedPlan[0].destinationPath.parent_path() == groupedPlan[1].destinationPath.parent_path(),
        "Sidecars and proxies stay beside their primary media asset");
    const cardingest::ImportPlanner normalizedPlanner(cardingest::DirectoryTemplate{}, true);
    const auto normalizedPlan = normalizedPlanner.plan(
        volume, classification, groupedFiles, destination.path(), {});
    expect(normalizedPlan[0].destinationPath.stem() == normalizedPlan[1].destinationPath.stem() &&
           normalizedPlan[0].destinationPath.extension() == ".MP4" &&
           normalizedPlan[1].destinationPath.extension() == ".LRV",
        "Optional normalized naming renames an asset group as one unit and preserves extensions");
}

void testCopyStateMachine() {
    cardingest::CopyStateMachine machine;
    machine.transitionTo(cardingest::CopyState::Planned);
    machine.transitionTo(cardingest::CopyState::Copying);
    machine.transitionTo(cardingest::CopyState::Paused);
    machine.transitionTo(cardingest::CopyState::Copying);
    machine.transitionTo(cardingest::CopyState::SourceHashed);
    machine.transitionTo(cardingest::CopyState::DestinationVerifying);
    machine.transitionTo(cardingest::CopyState::Verified);
    machine.transitionTo(cardingest::CopyState::Committed);
    expect(machine.state() == cardingest::CopyState::Committed, "Happy-path state sequence commits");
    expect(!machine.canTransitionTo(cardingest::CopyState::Copying), "Committed state is terminal");

    bool rejected = false;
    try {
        cardingest::CopyStateMachine invalid;
        invalid.transitionTo(cardingest::CopyState::Verified);
    } catch (const cardingest::InvalidCopyTransition&) {
        rejected = true;
    }
    expect(rejected, "Invalid state transition is rejected");
}

void testBlake3() {
    TempDirectory temporary;
    const auto empty = temporary.path() / "empty.bin";
    writeFile(empty, "");
    const auto abc = temporary.path() / "abc.bin";
    writeFile(abc, "abc");
    const cardingest::Blake3HashProvider hasher;
    const std::stop_source stopSource;
    expect(hasher.algorithm() == "BLAKE3-256", "BLAKE3 provider reports an explicit digest size");
    expect(hasher.hashFile(empty, stopSource.get_token()) ==
        "af1349b9f5f9a1a6a0404dea36dcc9499bcb25c9adc112b7cc9a93cae41f3262",
        "BLAKE3 empty-file test vector matches");
    expect(hasher.hashFile(abc, stopSource.get_token()) ==
        "6437b3ac38465133ffb63b75273a8db548c558465d79db03fd359c6cd5bd9d85",
        "BLAKE3 abc test vector matches");
}

void testSQLiteCatalog() {
    TempDirectory temporary;
    const auto databasePath = temporary.path() / "catalog.db";
    {
        std::cout << "  catalog: open\n" << std::flush;
        cardingest::SQLiteCatalog catalog(databasePath);
        std::cout << "  catalog: pragmas\n" << std::flush;
        expect(catalog.sqliteVersionNumber() >= 3051003, "Embedded SQLite meets the minimum safe version");
        expect(catalog.schemaVersion() == 6, "All catalog migrations are applied");
        expect(catalog.journalMode() == "wal", "Catalog uses WAL journaling");

        cardingest::VolumeInfo sessionVolume;
        sessionVolume.stableId = "test-device";
        sessionVolume.label = "TESTCARD";
        sessionVolume.fileSystem = "exFAT";
        sessionVolume.busType = "SD";
        sessionVolume.capacityBytes = 64ULL * 1024ULL * 1024ULL * 1024ULL;
        cardingest::DeviceClassification sessionClassification;
        sessionClassification.category = cardingest::DeviceCategory::Camera;
        sessionClassification.manufacturer = "Test Camera";
        const auto sessionId = catalog.beginImportSession(
            sessionVolume, sessionClassification, temporary.path() / "library");
        expect(catalog.importSessionState(sessionId) == std::optional<std::string>{"RUNNING"},
            "Import session and device profile are persisted before work starts");
        catalog.completeImportSession(sessionId, "COMPLETED");
        expect(catalog.importSessionState(sessionId) == std::optional<std::string>{"COMPLETED"},
            "Import session completion is durable");
        expect(catalog.defaultDirectoryTemplate() ==
            "{year}/{date}/{device_type}/{camera_model}/{media_type}",
            "Catalog exposes the migrated default directory template");
        catalog.setDefaultDirectoryTemplate("{year}/{camera_model}/{media_type}");
        expect(catalog.defaultDirectoryTemplate() == "{year}/{camera_model}/{media_type}",
            "User directory template persists through the catalog API");
        cardingest::DeviceProfileRecord confirmedProfile{
            "test-device", cardingest::DeviceCategory::ActionCamera,
            "GoPro", "HERO13", "China Standard Time", true};
        catalog.confirmDeviceProfile(confirmedProfile);
        const auto loadedProfile = catalog.deviceProfile("test-device");
        expect(loadedProfile && loadedProfile->userConfirmed &&
               loadedProfile->category == cardingest::DeviceCategory::ActionCamera &&
               loadedProfile->timezoneId == "China Standard Time",
            "User-corrected device type and timezone are remembered");
        catalog.setSetting("theme", "dark");
        expect(catalog.setting("theme") == std::optional<std::string>{"dark"},
            "Application setting round-trips through SQLite");
        const auto projectRoot = temporary.path() / "library/Projects/Test Project";
        const auto projectId = catalog.ensureProject("Test Project", projectRoot);
        auto projects = catalog.projects();
        expect(projectId > 0 && projects.size() == 1 && projects[0].name == "Test Project",
            "Copy projects are persisted as first-class catalog records");
        catalog.updateProjectState(projectId, "ARCHIVED", temporary.path() / "archive/Test Project");
        expect(catalog.projects().empty() && catalog.projects(true).front().state == "ARCHIVED",
            "Archived projects remain recoverable but leave the active project list");

        cardingest::KnownFileRecord record;
        record.source = {"test-device", "DCIM/IMG_0001.JPG", 3, 42,
            std::string{"6437b3ac38465133ffb63b75273a8db548c558465d79db03fd359c6cd5bd9d85"}};
        record.destinationPath = temporary.path() / "library/IMG_0001.JPG";
        record.contentHash = record.source.contentHash;
        record.state = cardingest::CopyState::Committed;
        std::cout << "  catalog: record\n" << std::flush;
        catalog.recordCommittedFile(record, "BLAKE3-256");

        std::cout << "  catalog: query\n" << std::flush;
        const auto deviceFiles = catalog.filesForDevice("test-device");
        expect(deviceFiles.size() == 1, "Committed file can be queried by device");
        expect(deviceFiles[0].state == cardingest::CopyState::Committed, "Committed state round-trips");
        const auto byHash = catalog.findByHash("BLAKE3-256", *record.contentHash, 3);
        expect(byHash.has_value(), "Committed content can be found by full hash");
        expect(byHash && byHash->destinationPath == record.destinationPath,
            "Hash lookup returns the canonical destination");

        cardingest::SourceIdentity pendingSource{
            "test-device", "DCIM/VID_0002.MP4", 120, 99, std::nullopt};
        const auto pendingDestination = temporary.path() / "library/VID_0002.MP4";
        const auto jobId = catalog.beginCopyJob(pendingSource, pendingDestination, sessionId);
        auto incomplete = catalog.incompleteCopyJobs();
        expect(incomplete.size() == 1 && incomplete[0].state == cardingest::CopyState::Planned,
            "Planned copy job is persisted for crash recovery");
        const auto partial = temporary.path() / "library/VID_0002.MP4.partial-test";
        catalog.updateCopyJob(jobId, cardingest::CopyState::Copying, 64, partial);
        incomplete = catalog.incompleteCopyJobs();
        expect(incomplete[0].completedBytes == 64 && incomplete[0].temporaryPath == partial,
            "Partial path and progress survive in the catalog");
        catalog.commitCopyJob(jobId, "BLAKE3-256",
            "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa", 120, true);
        expect(catalog.incompleteCopyJobs().empty(), "Committed jobs leave the recovery queue atomically");
        const auto sessions = catalog.recentImportSessions();
        expect(sessions.size() == 1 && sessions[0].sessionId == sessionId &&
               sessions[0].fileCount == 1 && sessions[0].importedFileCount == 1 &&
               sessions[0].completedBytes == 120,
            "Import history reloads session file count and committed byte totals");
        catalog.updateProjectState(projectId, "ACTIVE", projectRoot);
        catalog.assignImportSessionProject(sessionId, projectId);
        expect(catalog.recentImportSessions().front().projectName == "Test Project",
            "Imported materials can be linked to a project without moving their files");
        catalog.assignImportSessionProject(sessionId, std::nullopt);
        expect(catalog.recentImportSessions().front().projectName.empty(),
            "A software project link can be removed without deleting imported materials");

        const auto processorInput = temporary.path() / "library/Video/clip.mp4";
        const auto processorOutput = temporary.path() / "library/Proxies/Video/clip_proxy.mp4";
        writeFile(processorInput, "video");
        const auto processingId = catalog.enqueueProcessingJob(
            sessionId, "ffmpeg.proxy", processorInput, processorOutput, 50'000'000);
        const auto queued = catalog.nextQueuedProcessingJob();
        expect(processingId > 0 && queued && queued->pluginId == "ffmpeg.proxy" &&
               queued->expectedDuration100ns == 50'000'000,
            "Processing plug-in jobs are durably queued with media duration");
        catalog.updateProcessingJob(processingId, cardingest::ProcessingJobState::Running, 0.5);
        expect(catalog.processingJobs().front().state == cardingest::ProcessingJobState::Running &&
               catalog.processingJobs().front().progress == 0.5,
            "Processing progress survives catalog reloads");
        catalog.retryProcessingJob(processingId);
        expect(catalog.nextQueuedProcessingJob()->jobId == processingId,
            "Failed or interrupted processing can be safely requeued");

        cardingest::ProcessingSelection selection;
        selection.sourceDirectories.push_back("DCIM/VIDEO");
        expect(cardingest::ProcessingPipeline::selectionMatches(
                temporary.path() / "card", temporary.path() / "card/DCIM/VIDEO/a.mp4", selection) &&
               !cardingest::ProcessingPipeline::selectionMatches(
                temporary.path() / "card", temporary.path() / "card/DCIM/PHOTO/a.jpg", selection),
            "Processing selection scopes plug-ins to selected source directories");
        expect(cardingest::ProcessingPipeline::outputPath(
                temporary.path() / "library", processorInput, "ffmpeg.proxy") == processorOutput,
            "Proxy outputs use a separate mirrored tree without touching originals");

        const auto recoverySourceRoot = temporary.path() / "reinserted-card";
        writeFile(recoverySourceRoot / "DCIM/recover.bin", "abc");
        cardingest::SourceIdentity recoverySource{
            "test-device", "DCIM/recover.bin", 3, 1234,
            std::string{"6437b3ac38465133ffb63b75273a8db548c558465d79db03fd359c6cd5bd9d85"}};
        const auto recoveredDestination = temporary.path() / "library/recover.bin";
        const auto recoveryJobId = catalog.beginCopyJob(recoverySource, recoveredDestination);
        const auto completedPartial = temporary.path() / "library/recover.bin.partial-recovery";
        writeFile(completedPartial, "abc");
        catalog.updateCopyJob(recoveryJobId, cardingest::CopyState::DestinationVerifying, 3,
            completedPartial);
        cardingest::RecoveryManager recovery(catalog,
            std::make_shared<cardingest::Blake3HashProvider>());
        const auto recovered = recovery.reconcile(recoverySourceRoot, std::stop_source{}.get_token());
        expect(recovered.size() == 1 && recovered[0].disposition ==
            cardingest::RecoveryDisposition::CommittedVerifiedPartial,
            "Recovery atomically commits a complete partial after independent BLAKE3 verification");
        expect(std::filesystem::exists(recoveredDestination) && !std::filesystem::exists(completedPartial),
            "Recovered content has only its formal destination name");
        std::cout << "  catalog: close\n" << std::flush;
    }
    {
        std::cout << "  catalog: reopen\n" << std::flush;
        cardingest::SQLiteCatalog reopened(databasePath);
        expect(reopened.filesForDevice("test-device").size() == 3,
            "Import and recovery history survives catalog close and reopen");
        std::cout << "  catalog: done\n" << std::flush;
    }
}

void testSafeTransfer() {
    TempDirectory temporary;
    const auto sourcePath = temporary.path() / "source/card.bin";
    const std::string contents = "camera-media-payload";
    writeFile(sourcePath, contents);
    const auto sourceTimeBeforeTests = std::filesystem::last_write_time(sourcePath);

    cardingest::ImportPlanEntry entry;
    entry.source.sourcePath = sourcePath;
    entry.source.relativePath = "DCIM/card.bin";
    entry.source.size = contents.size();
    entry.destinationPath = temporary.path() / "library/card.bin";
    entry.disposition = cardingest::ImportDisposition::New;

    auto hasher = std::make_shared<cardingest::Blake3HashProvider>();
    cardingest::SafeTransferEngine engine(hasher, cardingest::VerificationMode::Strict, 4);
    std::uint64_t lastProgress = 0;
    std::vector<cardingest::TransferEvent> events;
    engine.setObserver([&](const cardingest::TransferEvent& event) { events.push_back(event); });
    const std::stop_source stopSource;
    const auto result = engine.transfer(entry, stopSource.get_token(),
        [&](const std::uint64_t completed, const std::uint64_t) { lastProgress = completed; });
    expect(result.finalState == cardingest::CopyState::Committed, "Verified transfer reaches committed state");
    expect(result.destinationHash && *result.destinationHash == result.sourceHash,
        "Strict transfer independently verifies destination content");
    expect(result.temporaryPath.empty(), "Committed result no longer exposes a partial path");
    expect(lastProgress == contents.size(), "Transfer progress reaches the source size");
    expect(std::filesystem::exists(entry.destinationPath), "Verified file receives its formal destination name");
    std::ifstream imported(entry.destinationPath, std::ios::binary);
    const std::string importedContents((std::istreambuf_iterator<char>(imported)), {});
    expect(importedContents == contents, "Committed destination content matches the source");
    expect(!events.empty() && events.front().state == cardingest::CopyState::Planned &&
           events.back().state == cardingest::CopyState::Committed,
        "Transfer observer exposes the durable state sequence to persistence and UI layers");
    expect(std::ranges::any_of(events, [](const cardingest::TransferEvent& event) {
        return event.state == cardingest::CopyState::Copying && !event.temporaryPath.empty();
    }), "Transfer observer publishes the partial path before copy progress");
    const auto expectedHash = result.sourceHash;

    writeFile(temporary.path() / "existing.bin", "do-not-overwrite");
    entry.destinationPath = temporary.path() / "existing.bin";
    bool refusedOverwrite = false;
    try {
        (void)engine.transfer(entry, stopSource.get_token(), {});
    } catch (const cardingest::TransferError&) {
        refusedOverwrite = true;
    }
    expect(refusedOverwrite, "Transfer refuses an occupied destination");
    std::ifstream existing(entry.destinationPath, std::ios::binary);
    const std::string existingContents((std::istreambuf_iterator<char>(existing)), {});
    expect(existingContents == "do-not-overwrite", "Occupied destination remains unchanged");

    entry.destinationPath = temporary.path() / "no-space.bin";
    cardingest::SafeTransferEngine noSpaceEngine(hasher, cardingest::VerificationMode::Strict, 4,
        [](const std::filesystem::path&, std::error_code& error) {
            error.clear();
            return std::uintmax_t{0};
        });
    bool rejectedForSpace = false;
    try {
        (void)noSpaceEngine.transfer(entry, stopSource.get_token(), {});
    } catch (const cardingest::TransferError& error) {
        rejectedForSpace = error.code() == "insufficient_space";
    }
    expect(rejectedForSpace && !std::filesystem::exists(entry.destinationPath),
        "Insufficient-space preflight produces no partial or formal destination file");

    entry.destinationPath = temporary.path() / "cancelled.bin";
    cardingest::SafeTransferEngine cancellingEngine(hasher, cardingest::VerificationMode::Strict, 4);
    std::filesystem::path retainedPartial;
    bool cancelled = false;
    try {
        (void)cancellingEngine.transfer(entry, stopSource.get_token(),
            [&](const std::uint64_t completed, const std::uint64_t) {
                if (completed >= 4) cancellingEngine.cancel();
            });
    } catch (const cardingest::TransferCancelled& error) {
        cancelled = true;
        retainedPartial = error.temporaryPath();
    }
    expect(cancelled, "Cancellation is observed during buffered copying");
    expect(!std::filesystem::exists(entry.destinationPath), "Cancelled transfer never creates a formal destination");
    expect(!retainedPartial.empty() && std::filesystem::exists(retainedPartial),
        "Cancelled transfer retains an explicitly partial file for recovery");

    entry.destinationPath = temporary.path() / "tampered.bin";
    entry.source.contentHash = expectedHash;
    cardingest::SafeTransferEngine tamperedEngine(hasher, cardingest::VerificationMode::Strict, 4);
    tamperedEngine.setObserver([](const cardingest::TransferEvent& event) {
        if (event.state == cardingest::CopyState::SourceHashed) {
            std::fstream partial(event.temporaryPath, std::ios::binary | std::ios::in | std::ios::out);
            partial.put('X');
        }
    });
    bool detectedTampering = false;
    try {
        (void)tamperedEngine.transfer(entry, stopSource.get_token(), {});
    } catch (const cardingest::TransferError& error) {
        detectedTampering = error.code() == "verification_failed";
    }
    expect(detectedTampering && !std::filesystem::exists(entry.destinationPath),
        "Strict mode detects destination partial tampering and never commits it");

    entry.destinationPath = temporary.path() / "removed-device.bin";
    cardingest::SafeTransferEngine removalEngine(hasher, cardingest::VerificationMode::Strict, 4);
    std::stop_source removalStop;
    bool stoppedForRemoval = false;
    try {
        (void)removalEngine.transfer(entry, removalStop.get_token(),
            [&](const std::uint64_t complete, const std::uint64_t) {
                if (complete >= 4) removalStop.request_stop();
            });
    } catch (const cardingest::TransferCancelled& error) {
        stoppedForRemoval = error.code() == "cancelled";
    }
    expect(stoppedForRemoval && !std::filesystem::exists(entry.destinationPath),
        "A device-removal stop token cancels transfer without a formal destination");

    const auto blockedParent = temporary.path() / "blocked-parent";
    writeFile(blockedParent, "not-a-directory");
    entry.destinationPath = blockedParent / "file.bin";
    bool writeSetupFailedSafely = false;
    try {
        (void)engine.transfer(entry, stopSource.get_token(), {});
    } catch (const cardingest::TransferError&) {
        writeSetupFailedSafely = true;
    }
    expect(writeSetupFailedSafely && !std::filesystem::exists(entry.destinationPath),
        "Destination setup failure cannot create a false completed file");

    entry.destinationPath = temporary.path() / "changed-after-plan.bin";
    entry.source.contentHash = std::string(64, '0');
    bool rejectedChangedContent = false;
    try {
        (void)engine.transfer(entry, stopSource.get_token(), {});
    } catch (const cardingest::TransferError&) {
        rejectedChangedContent = true;
    }
    expect(rejectedChangedContent && !std::filesystem::exists(entry.destinationPath),
        "Transfer rejects content that changed after differential planning");
    expect(std::filesystem::last_write_time(sourcePath) == sourceTimeBeforeTests,
        "All transfer and fault paths leave the source timestamp unchanged");
    expect(hasher->hashFile(sourcePath, stopSource.get_token()) == expectedHash,
        "All transfer and fault paths leave source content unchanged");
}

void testWindowsDeviceLayer() {
    cardingest::WindowsVolumeInspector inspector;
    const auto volumes = inspector.enumerateMountedVolumes();
    expect(!volumes.empty(), "Windows volume inspector finds at least the system volume");
    if (!volumes.empty()) {
        expect(!volumes.front().rootPath.empty(), "Mounted volume has a root path");
        expect(!volumes.front().stableId.empty(), "Mounted volume has a stable identity");
        expect(volumes.front().capacityBytes > 0, "Mounted volume reports capacity");
    }
    expect(std::ranges::any_of(volumes, [](const cardingest::VolumeInfo& volume) {
        return !volume.deviceInstanceId.empty() || !volume.deviceProduct.empty();
    }), "SetupAPI resolves a physical device identity for at least one mounted volume");

    cardingest::WindowsDeviceMonitor monitor;
    monitor.setEventHandler([](const cardingest::DeviceEvent&) {});
    monitor.start();
    expect(!monitor.enumerate().empty(), "Started monitor can enumerate mounted volumes");
    monitor.stop();
    monitor.start();
    monitor.stop();
    expect(true, "Windows device monitor starts, stops and restarts without deadlock");
}

void testScheduler() {
    cardingest::ImportScheduler scheduler(2);
    std::atomic_int activeCardA{0};
    std::atomic_int maxCardA{0};
    std::atomic_int activeTotal{0};
    std::atomic_int maxTotal{0};
    const auto task = [&](const bool cardA) {
        return [&, cardA](const std::stop_token) {
            const int same = cardA ? ++activeCardA : 0;
            const int total = ++activeTotal;
            if (cardA) maxCardA.store(std::max(maxCardA.load(), same));
            maxTotal.store(std::max(maxTotal.load(), total));
            std::this_thread::sleep_for(std::chrono::milliseconds(40));
            --activeTotal;
            if (cardA) --activeCardA;
        };
    };
    auto firstA = scheduler.submit("card-a", task(true));
    auto secondA = scheduler.submit("card-a", task(true));
    auto cardB = scheduler.submit("card-b", task(false));
    firstA.get();
    secondA.get();
    cardB.get();
    expect(maxCardA.load() == 1, "Scheduler serializes reads from the same source device");
    expect(maxTotal.load() == 2, "Scheduler uses bounded concurrency across different devices");
    expect(scheduler.workerCount() == 2, "Scheduler exposes its configured concurrency bound");

    std::atomic<int> destinationActive{0};
    std::atomic<int> maxDestinationActive{0};
    const auto destinationTask = [&](const std::stop_token) {
        const int current = ++destinationActive;
        maxDestinationActive.store(std::max(maxDestinationActive.load(), current));
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        --destinationActive;
    };
    auto destinationA = scheduler.submit("card-c", "disk-hdd", true, destinationTask);
    auto destinationB = scheduler.submit("card-d", "disk-hdd", true, destinationTask);
    destinationA.get();
    destinationB.get();
    expect(maxDestinationActive.load() == 1,
        "Scheduler can serialize different cards writing to the same mechanical destination");
}

void testImportService() {
    TempDirectory temporary;
    const auto source = temporary.path() / "card";
    const auto destination = temporary.path() / "library";
    writeFile(source / "DCIM/100MEDIA/IMG_0100.JPG", "photo-payload");
    writeFile(source / "DCIM/100MEDIA/IMG_0100.XMP", "sidecar-payload");
    writeFile(source / "DCIM/100MEDIA/VID_0101.MP4", "video-payload");
    writeFile(source / "PRIVATE/NOT_SELECTED.JPG", "excluded-payload");
    cardingest::ImportService service;
    std::vector<cardingest::ImportEvent> importEvents;
    cardingest::ImportRequest request{source, destination, cardingest::VerificationMode::Strict};
    request.includedDirectories = {source / "DCIM"};
    request.projectName = "Project: A";
    const auto preview = std::make_shared<cardingest::ImportPreview>(
        service.analyze(request, std::stop_source{}.get_token()));
    expect(preview->newFiles == 3 && preview->duplicates == 0 && preview->transferBytes > 0,
        "Preflight analysis classifies the import plan before destination writes begin");
    expect(preview->files.size() == 3 && std::ranges::all_of(preview->plan, [&](const auto& entry) {
        const auto relative = entry.destinationPath.lexically_relative(destination);
        return !relative.empty() && *relative.begin() != "..";
    }), "Partial-directory imports filter the source while project ownership stays a software link");
    auto confirmedRequest = request;
    confirmedRequest.preview = preview;
    const auto first = service.run(confirmedRequest, std::stop_source{}.get_token(),
        [&](const cardingest::ImportEvent& event) { importEvents.push_back(event); });
    expect(first.discovered == 3 && first.imported == 3 && first.skipped == 0,
        "Application service performs an end-to-end strict import");
    expect(!importEvents.empty() && importEvents.back().phase == cardingest::ImportPhase::Complete,
        "Application service publishes a complete lifecycle for the UI");
    expect(std::ranges::any_of(importEvents, [](const cardingest::ImportEvent& event) {
        return event.phase == cardingest::ImportPhase::Copying && event.total > 0 &&
               event.fileTotal > 0 && event.bytesPerSecond >= 0.0 &&
               event.averageBytesPerSecond >= 0.0;
    }), "Application service reports total, per-file and speed progress fields");
    expect(first.sessionId > 0 && std::filesystem::exists(first.manifestPath) &&
           std::filesystem::exists(first.checksumPath),
        "Completed import atomically exports a JSON manifest and BLAKE3 checksum list");
    const auto second = service.run(request, std::stop_source{}.get_token());
    expect(second.imported == 0 && second.skipped == 3,
        "Application service performs a differential second import");
    cardingest::SQLiteCatalog catalog(destination / ".cardingest/catalog.db");
    const auto history = catalog.recentImportSessions();
    expect(history.size() == 2 && history[0].fileCount == 3 && history[0].projectName == "Project_ A",
        "Session history retains discovered counts and project ownership for duplicate-only imports");
    expect(std::filesystem::exists(destination / ".cardingest/logs/cardingest.log"),
        "Application service emits a persistent UTF-8 technical log");
}

} // namespace

int main() {
    std::cout << "[1/11] classifier\n" << std::flush;
    testClassifier();
    std::cout << "[2/11] scanner\n" << std::flush;
    testScannerAndGrouping();
    std::cout << "[3/11] directory template\n" << std::flush;
    testDirectoryTemplate();
    std::cout << "[4/11] planner\n" << std::flush;
    testPlanner();
    std::cout << "[5/11] state machine\n" << std::flush;
    testCopyStateMachine();
    std::cout << "[6/11] BLAKE3\n" << std::flush;
    testBlake3();
    std::cout << "[7/11] SQLite catalog\n" << std::flush;
    testSQLiteCatalog();
    std::cout << "[8/11] safe transfer\n" << std::flush;
    testSafeTransfer();
    std::cout << "[9/11] Windows device layer\n" << std::flush;
    testWindowsDeviceLayer();
    std::cout << "[10/11] bounded scheduler\n" << std::flush;
    testScheduler();
    std::cout << "[11/11] application service\n" << std::flush;
    testImportService();

    if (failures == 0) {
        std::cout << "All CardIngest core tests passed.\n";
        return 0;
    }
    std::cerr << failures << " test assertion(s) failed.\n";
    return 1;
}
