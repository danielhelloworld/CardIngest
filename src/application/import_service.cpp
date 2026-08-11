#include "cardingest/application/import_service.hpp"

#include "cardingest/catalog/sqlite_catalog.hpp"
#include "cardingest/classifier/device_classifier.hpp"
#include "cardingest/device/windows_volume_inspector.hpp"
#include "cardingest/metadata/windows_shell_metadata_provider.hpp"
#include "cardingest/planner/import_planner.hpp"
#include "cardingest/recovery/recovery_manager.hpp"
#include "cardingest/scanner/media_scanner.hpp"
#include "cardingest/transfer/safe_transfer_engine.hpp"
#include "cardingest/verification/blake3_hash_provider.hpp"

#include <memory>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <chrono>
#include <iomanip>
#include <mutex>
#include <stdexcept>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#endif

namespace cardingest {
namespace {

std::string utf8Path(const std::filesystem::path& path) {
    const auto value = path.generic_u8string();
    return {value.begin(), value.end()};
}

bool needsTransfer(const ImportDisposition disposition) {
    return disposition == ImportDisposition::New || disposition == ImportDisposition::NameCollision ||
           disposition == ImportDisposition::ChangedSource || disposition == ImportDisposition::Partial;
}

bool isWithin(const std::filesystem::path& candidate, const std::filesystem::path& root) {
    const auto relative = candidate.lexically_normal().lexically_relative(root.lexically_normal());
    if (relative.empty()) return candidate.lexically_normal() == root.lexically_normal();
    return *relative.begin() != "..";
}

std::vector<std::filesystem::path> canonicalIncludedDirectories(
    const ImportRequest& request,
    const std::filesystem::path& canonicalSource) {
    std::vector<std::filesystem::path> result;
    result.reserve(request.includedDirectories.size());
    for (const auto& requested : request.includedDirectories) {
        const auto candidate = std::filesystem::weakly_canonical(
            requested.is_absolute() ? requested : canonicalSource / requested);
        if (!isWithin(candidate, canonicalSource)) {
            throw std::invalid_argument("Included directories must be inside the source root");
        }
        std::error_code error;
        if (!std::filesystem::is_directory(candidate, error)) {
            throw std::invalid_argument("Included import path is not a directory");
        }
        result.push_back(candidate);
    }
    std::ranges::sort(result);
    result.erase(std::unique(result.begin(), result.end()), result.end());
    return result;
}

std::string normalizedProjectName(const std::string& projectName) {
    if (projectName.empty()) return {};
    return DirectoryTemplate::sanitizeComponent(projectName);
}

std::filesystem::path projectWorkspace(
    const std::filesystem::path& destinationRoot,
    const std::string& projectName) {
    if (projectName.empty()) return destinationRoot;
    return destinationRoot / "Projects" /
        std::filesystem::path(std::u8string(projectName.begin(), projectName.end()));
}

#ifdef _WIN32
std::wstring wide(const std::string& utf8) {
    if (utf8.empty()) return {};
    const int length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
        static_cast<int>(utf8.size()), nullptr, 0);
    if (length <= 0) return {};
    std::wstring result(static_cast<std::size_t>(length), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(),
        static_cast<int>(utf8.size()), result.data(), length);
    return result;
}

bool applyDeviceTimezone(CaptureTimestamp& timestamp, const std::string& timezoneId) {
    if (timestamp.zoneStatus != ZoneStatus::Unknown || timezoneId.empty() ||
        timestamp.source == TimeSource::FileCreationTime ||
        timestamp.source == TimeSource::FileModificationTime) return false;
    DYNAMIC_TIME_ZONE_INFORMATION zone{};
    const auto wanted = wide(timezoneId);
    bool found = false;
    for (DWORD index = 0;; ++index) {
        const DWORD result = EnumDynamicTimeZoneInformation(index, &zone);
        if (result == ERROR_NO_MORE_ITEMS) break;
        if (result != ERROR_SUCCESS) return false;
        if (wanted == zone.TimeZoneKeyName) { found = true; break; }
    }
    if (!found) return false;
    const std::time_t clock = std::chrono::system_clock::to_time_t(timestamp.value);
    std::tm components{};
    gmtime_s(&components, &clock);
    SYSTEMTIME local{};
    local.wYear = static_cast<WORD>(components.tm_year + 1900);
    local.wMonth = static_cast<WORD>(components.tm_mon + 1);
    local.wDay = static_cast<WORD>(components.tm_mday);
    local.wHour = static_cast<WORD>(components.tm_hour);
    local.wMinute = static_cast<WORD>(components.tm_min);
    local.wSecond = static_cast<WORD>(components.tm_sec);
    SYSTEMTIME utc{};
    if (!TzSpecificLocalTimeToSystemTimeEx(&zone, &local, &utc)) return false;
    FILETIME converted{};
    if (!SystemTimeToFileTime(&utc, &converted)) return false;
    ULARGE_INTEGER ticks{};
    ticks.LowPart = converted.dwLowDateTime;
    ticks.HighPart = converted.dwHighDateTime;
    constexpr std::uint64_t windowsToUnixEpoch = 116444736000000000ULL;
    if (ticks.QuadPart < windowsToUnixEpoch) return false;
    const auto unixTicks = static_cast<std::int64_t>(ticks.QuadPart - windowsToUnixEpoch);
    timestamp.normalizedUtc = std::chrono::system_clock::time_point{
        std::chrono::duration_cast<std::chrono::system_clock::duration>(
            std::chrono::duration<std::int64_t, std::ratio<1, 10000000>>(unixTicks))};
    timestamp.raw += "|device_timezone=" + timezoneId;
    timestamp.zoneStatus = ZoneStatus::DeviceDefault;
    return true;
}
#endif

std::string dispositionName(const ImportDisposition disposition) {
    switch (disposition) {
    case ImportDisposition::New: return "NEW";
    case ImportDisposition::ExactDuplicate: return "EXACT_DUPLICATE";
    case ImportDisposition::NameCollision: return "NAME_COLLISION";
    case ImportDisposition::MovedDuplicate: return "MOVED_DUPLICATE";
    case ImportDisposition::ChangedSource: return "CHANGED_SOURCE";
    case ImportDisposition::Partial: return "PARTIAL";
    case ImportDisposition::Verified: return "VERIFIED";
    case ImportDisposition::Failed: return "FAILED";
    }
    return "FAILED";
}

std::string jsonEscape(const std::string& value) {
    std::string escaped;
    escaped.reserve(value.size() + 8);
    for (const unsigned char character : value) {
        switch (character) {
        case '"': escaped += "\\\""; break;
        case '\\': escaped += "\\\\"; break;
        case '\b': escaped += "\\b"; break;
        case '\f': escaped += "\\f"; break;
        case '\n': escaped += "\\n"; break;
        case '\r': escaped += "\\r"; break;
        case '\t': escaped += "\\t"; break;
        default:
            if (character < 0x20) {
                constexpr char hex[] = "0123456789abcdef";
                escaped += "\\u00";
                escaped.push_back(hex[character >> 4U]);
                escaped.push_back(hex[character & 0x0FU]);
            } else escaped.push_back(static_cast<char>(character));
        }
    }
    return escaped;
}

void commitReport(const std::filesystem::path& partial, const std::filesystem::path& finalPath) {
    std::error_code error;
    std::filesystem::rename(partial, finalPath, error);
    if (error) throw std::runtime_error("Unable to commit import report: " + error.message());
}

void emit(const ImportEventHandler& handler, ImportEvent event) {
    if (handler) handler(event);
}

void technicalLog(
    const std::filesystem::path& destinationRoot,
    const std::string_view level,
    const std::string_view code,
    std::string message) {
    static std::mutex mutex;
    std::ranges::replace(message, '\n', ' ');
    std::ranges::replace(message, '\r', ' ');
    const auto directory = destinationRoot / ".cardingest/logs";
    std::error_code error;
    std::filesystem::create_directories(directory, error);
    if (error) return;
    const auto now = std::chrono::system_clock::now();
    const std::time_t clock = std::chrono::system_clock::to_time_t(now);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &clock);
#else
    gmtime_r(&clock, &utc);
#endif
    std::lock_guard lock(mutex);
    std::ofstream stream(directory / "cardingest.log", std::ios::binary | std::ios::app);
    if (!stream) return;
    stream << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ") << '\t' << level << '\t' << code << '\t'
           << message << '\n';
}

class TechnicalOperationGuard {
public:
    TechnicalOperationGuard(std::filesystem::path root, std::string operation)
        : root_(std::move(root)), operation_(std::move(operation)) {
        technicalLog(root_, "INFO", operation_ + "_started", "Operation started");
    }
    ~TechnicalOperationGuard() {
        if (!complete_ && std::uncaught_exceptions() > 0) {
            technicalLog(root_, "ERROR", operation_ + "_failed", "Operation terminated with an exception");
        }
    }
    void complete() {
        technicalLog(root_, "INFO", operation_ + "_completed", "Operation completed");
        complete_ = true;
    }

private:
    std::filesystem::path root_;
    std::string operation_;
    bool complete_{false};
};

class ImportSessionGuard {
public:
    ImportSessionGuard(SQLiteCatalog& catalog, const std::int64_t id) : catalog_(catalog), id_(id) {}
    ~ImportSessionGuard() {
        if (!complete_) {
            try { catalog_.completeImportSession(id_, "FAILED"); } catch (...) {}
        }
    }
    void complete() {
        finish("COMPLETED");
    }
    void finish(std::string state) {
        catalog_.completeImportSession(id_, std::move(state));
        complete_ = true;
    }

private:
    SQLiteCatalog& catalog_;
    std::int64_t id_;
    bool complete_{false};
};

} // namespace

void ImportControl::pause() {
    std::lock_guard lock(mutex_);
    paused_ = true;
    if (engine_) engine_->pause();
}

void ImportControl::resume() {
    std::lock_guard lock(mutex_);
    paused_ = false;
    if (engine_) engine_->resume();
}

void ImportControl::cancel() {
    std::lock_guard lock(mutex_);
    cancelled_ = true;
    if (engine_) engine_->cancel();
}

bool ImportControl::paused() const noexcept {
    std::lock_guard lock(mutex_);
    return paused_;
}

bool ImportControl::cancelled() const noexcept {
    std::lock_guard lock(mutex_);
    return cancelled_;
}

void ImportControl::attach(ITransferEngine& engine) {
    std::lock_guard lock(mutex_);
    engine_ = &engine;
    if (paused_) engine_->pause();
    if (cancelled_) engine_->cancel();
}

void ImportControl::detach() {
    std::lock_guard lock(mutex_);
    engine_ = nullptr;
}

ImportPreview ImportService::analyze(
    const ImportRequest& request,
    const std::stop_token stopToken,
    ImportEventHandler eventHandler) const {
    if (request.sourceRoot.empty() || request.destinationRoot.empty()) {
        throw std::invalid_argument("Source and destination roots are required");
    }
    const auto canonicalSource = std::filesystem::weakly_canonical(request.sourceRoot);
    const auto canonicalDestination = std::filesystem::weakly_canonical(request.destinationRoot);
    const auto relativeDestination = canonicalDestination.lexically_relative(canonicalSource);
    if (!relativeDestination.empty() && *relativeDestination.begin() != "..") {
        throw std::invalid_argument("Destination cannot be inside the source media directory");
    }
    TechnicalOperationGuard operation(request.destinationRoot, "analysis");

    ImportPreview preview;
    preview.sourceRoot = canonicalSource;
    preview.destinationRoot = canonicalDestination;
    preview.includedDirectories = canonicalIncludedDirectories(request, canonicalSource);
    preview.projectName = normalizedProjectName(request.projectName);
    WindowsVolumeInspector inspector;
    if (const auto inspected = inspector.inspect(request.sourceRoot)) preview.volume = *inspected;
    else {
        preview.volume.rootPath = request.sourceRoot;
        preview.volume.stableId = "path:" + utf8Path(canonicalSource);
    }

    std::filesystem::create_directories(request.destinationRoot / ".cardingest");
    SQLiteCatalog catalog(request.destinationRoot / ".cardingest/catalog.db");
    auto hasher = std::make_shared<Blake3HashProvider>();
    emit(eventHandler, {.phase=ImportPhase::Recovering, .message="Reconciling incomplete jobs"});
    RecoveryManager recovery(catalog, hasher);
    (void)recovery.reconcile(request.sourceRoot, stopToken, preview.volume.stableId);

    emit(eventHandler, {.phase=ImportPhase::Scanning, .message="Scanning media"});
    FilesystemMediaScanner scanner(std::make_shared<WindowsShellMetadataProvider>());
    preview.files = scanner.scan(request.sourceRoot, stopToken);
    if (!preview.includedDirectories.empty()) {
        std::erase_if(preview.files, [&](const MediaFile& file) {
            const auto sourcePath = file.sourcePath.lexically_normal();
            return std::ranges::none_of(preview.includedDirectories, [&](const auto& directory) {
                return isWithin(sourcePath, directory);
            });
        });
    }
    RuleBasedDeviceClassifier classifier;
    preview.classification = classifier.classify(preview.volume, preview.files);
    if (const auto profile = catalog.deviceProfile(preview.volume.stableId);
        profile && profile->userConfirmed) {
        preview.classification.category = profile->category;
        preview.classification.manufacturer = profile->manufacturer;
        preview.classification.model = profile->model;
        preview.classification.confidence = 1.0;
        preview.classification.evidence.push_back(
            {"profile.user_confirmed", "User-confirmed device profile", 100});
#ifdef _WIN32
        for (auto& file : preview.files) {
            if (file.captureTime) (void)applyDeviceTimezone(*file.captureTime, profile->timezoneId);
        }
#endif
    }

    std::uint64_t hashIndex = 0;
    for (auto& file : preview.files) {
        if (stopToken.stop_requested()) throw TransferCancelled("Import cancelled");
        emit(eventHandler, {.phase=ImportPhase::Hashing, .relativePath=file.relativePath,
            .completed=hashIndex, .total=preview.files.size(), .message="Hashing source"});
        file.contentHash = hasher->hashFile(file.sourcePath, stopToken);
        ++hashIndex;
    }

    emit(eventHandler, {.phase=ImportPhase::Planning, .total=preview.files.size(),
        .message="Planning differential import"});
    const auto known = catalog.filesForDevice(preview.volume.stableId);
    const bool normalizedNaming = catalog.setting("normalized_naming") ==
        std::optional<std::string>{"true"};
    ImportPlanner planner(DirectoryTemplate(catalog.defaultDirectoryTemplate()), normalizedNaming);
    preview.plan = planner.plan(preview.volume, preview.classification, preview.files,
        canonicalDestination, known);
    for (const auto& entry : preview.plan) {
        if (needsTransfer(entry.disposition)) {
            ++preview.newFiles;
            preview.transferBytes += entry.source.size;
        } else if (entry.disposition == ImportDisposition::NameCollision) {
            ++preview.conflicts;
        } else {
            ++preview.duplicates;
        }
        if (entry.disposition == ImportDisposition::NameCollision) ++preview.conflicts;
    }
    operation.complete();
    return preview;
}

ImportSummary ImportService::run(
    const ImportRequest& request,
    const std::stop_token stopToken,
    ImportEventHandler eventHandler) const {
    if (request.sourceRoot.empty() || request.destinationRoot.empty()) {
        throw std::invalid_argument("Source and destination roots are required");
    }
    const auto canonicalSource = std::filesystem::weakly_canonical(request.sourceRoot);
    const auto canonicalDestination = std::filesystem::weakly_canonical(request.destinationRoot);
    const auto includedDirectories = canonicalIncludedDirectories(request, canonicalSource);
    const auto projectName = normalizedProjectName(request.projectName);
    const auto relativeDestination = canonicalDestination.lexically_relative(canonicalSource);
    if (!relativeDestination.empty() && *relativeDestination.begin() != "..") {
        throw std::invalid_argument("Destination cannot be inside the source media directory");
    }
    TechnicalOperationGuard operation(request.destinationRoot, "import");

    std::shared_ptr<const ImportPreview> preview = request.preview;
    if (!preview) preview = std::make_shared<ImportPreview>(analyze(request, stopToken, eventHandler));
    if (std::filesystem::weakly_canonical(preview->sourceRoot) != canonicalSource ||
        std::filesystem::weakly_canonical(preview->destinationRoot) != canonicalDestination ||
        preview->includedDirectories != includedDirectories || preview->projectName != projectName) {
        throw std::invalid_argument("Import preview scope does not match the import request");
    }

    ImportSummary summary;
    summary.volume = preview->volume;
    summary.classification = preview->classification;
    summary.discovered = preview->files.size();
    const auto& plan = preview->plan;

    std::filesystem::create_directories(request.destinationRoot / ".cardingest");
    SQLiteCatalog catalog(request.destinationRoot / ".cardingest/catalog.db");
    auto hasher = std::make_shared<Blake3HashProvider>();
    const auto sessionId = catalog.beginImportSession(
        summary.volume, summary.classification, request.destinationRoot,
        preview->projectName, projectWorkspace(canonicalDestination, preview->projectName));
    summary.sessionId = sessionId;
    ImportSessionGuard session(catalog, sessionId);
    catalog.recordMediaInventory(sessionId, summary.volume.stableId, preview->files);
    catalog.updateImportSessionStats(sessionId, summary.discovered, 0, 0, 0);

    SafeTransferEngine transfer(hasher, request.verificationMode);
    if (request.control) request.control->attach(transfer);
    struct ControlDetach {
        std::shared_ptr<ImportControl> control;
        ~ControlDetach() { if (control) control->detach(); }
    } controlDetach{request.control};
    std::vector<std::string> finalStates(plan.size(), "SKIPPED");
    std::uint64_t totalTransferBytes = 0;
    for (const auto& entry : plan) if (needsTransfer(entry.disposition)) totalTransferBytes += entry.source.size;
    std::uint64_t completedBeforeFile = 0;
    const auto transferStarted = std::chrono::steady_clock::now();
    auto speedSampleTime = transferStarted;
    std::uint64_t speedSampleBytes = 0;
    double currentSpeed = 0.0;

    for (std::size_t planIndex = 0; planIndex < plan.size(); ++planIndex) {
        const auto& entry = plan[planIndex];
        if (!needsTransfer(entry.disposition)) {
            ++summary.skipped;
            if (entry.source.contentHash) {
                if (const auto canonical = catalog.findByHash(
                        hasher->algorithm(), *entry.source.contentHash, entry.source.size)) {
                    const SourceIdentity duplicateSource{summary.volume.stableId,
                        entry.source.relativePath, entry.source.size,
                        entry.source.modifiedAt.time_since_epoch().count(), entry.source.contentHash};
                    catalog.recordDuplicate(sessionId, duplicateSource, canonical->source,
                        dispositionName(entry.disposition));
                }
            }
            catalog.updateImportSessionStats(sessionId, summary.discovered, summary.imported,
                summary.skipped, summary.bytesImported);
            continue;
        }
        SourceIdentity identity{summary.volume.stableId, entry.source.relativePath, entry.source.size,
            entry.source.modifiedAt.time_since_epoch().count(), entry.source.contentHash};
        const auto jobId = catalog.beginCopyJob(identity, entry.destinationPath, sessionId);
        std::uint64_t persistedBytes = 0;
        CopyState persistedState = CopyState::Planned;
        transfer.setObserver([&](const TransferEvent& event) {
            const bool stateChanged = event.state != persistedState;
            const bool checkpoint = event.completedBytes >= persistedBytes + 64ULL * 1024ULL * 1024ULL;
            if (event.state != CopyState::Committed &&
                (stateChanged || checkpoint || event.completedBytes == event.totalBytes)) {
                catalog.updateCopyJob(jobId, event.state, event.completedBytes, event.temporaryPath);
                persistedState = event.state;
                persistedBytes = event.completedBytes;
            }
            const auto overallCompleted = completedBeforeFile + event.completedBytes;
            const double elapsed = std::chrono::duration<double>(
                std::chrono::steady_clock::now() - transferStarted).count();
            const double averageSpeed = elapsed > 0.0 ? static_cast<double>(overallCompleted) / elapsed : 0.0;
            const auto now = std::chrono::steady_clock::now();
            const double sampleSeconds = std::chrono::duration<double>(now - speedSampleTime).count();
            if (sampleSeconds >= 0.2 || overallCompleted == totalTransferBytes) {
                currentSpeed = static_cast<double>(overallCompleted - speedSampleBytes) / sampleSeconds;
                speedSampleTime = now;
                speedSampleBytes = overallCompleted;
            }
            const double eta = averageSpeed > 0.0 ?
                static_cast<double>(totalTransferBytes - overallCompleted) / averageSpeed : 0.0;
            emit(eventHandler, {.phase=event.state == CopyState::DestinationVerifying ?
                    ImportPhase::Verifying : ImportPhase::Copying,
                .relativePath=entry.source.relativePath,
                .completed=overallCompleted, .total=totalTransferBytes,
                .fileCompleted=event.completedBytes, .fileTotal=event.totalBytes,
                .bytesPerSecond=currentSpeed, .averageBytesPerSecond=averageSpeed,
                .etaSeconds=eta, .message="Transferring media"});
        });
        try {
            const auto result = transfer.transfer(entry, stopToken, {});
            catalog.commitCopyJob(jobId, hasher->algorithm(), result.sourceHash, result.bytesCopied,
                request.verificationMode == VerificationMode::Strict);
            ++summary.imported;
            summary.bytesImported += result.bytesCopied;
            completedBeforeFile += result.bytesCopied;
            finalStates[planIndex] = "COMMITTED";
            catalog.updateImportSessionStats(sessionId, summary.discovered, summary.imported,
                summary.skipped, summary.bytesImported);
        } catch (const TransferCancelled& error) {
            catalog.updateCopyJob(jobId, CopyState::Cancelled, persistedBytes, error.temporaryPath(),
                "cancelled", error.what());
            technicalLog(request.destinationRoot, "WARN", "cancelled", error.what());
            session.finish("CANCELLED");
            throw;
        } catch (const TransferError& error) {
            catalog.updateCopyJob(jobId, CopyState::Failed, persistedBytes, error.temporaryPath(),
                error.code(), std::string(error.what()) + " | action=" + error.recoveryAction());
            technicalLog(request.destinationRoot, "ERROR", error.code(),
                std::string(error.what()) + " | action=" + error.recoveryAction());
            throw;
        }
    }
    const auto reportDirectory = request.destinationRoot / ".cardingest/reports";
    std::filesystem::create_directories(reportDirectory);
    summary.manifestPath = reportDirectory / ("import-" + std::to_string(sessionId) + ".json");
    summary.checksumPath = reportDirectory / ("import-" + std::to_string(sessionId) + ".blake3");
    const auto manifestPartial = summary.manifestPath.string() + ".partial";
    const auto checksumPartial = summary.checksumPath.string() + ".partial";
    {
        std::ofstream manifest(manifestPartial, std::ios::binary | std::ios::trunc);
        std::ofstream checksums(checksumPartial, std::ios::binary | std::ios::trunc);
        if (!manifest || !checksums) throw std::runtime_error("Unable to create import report");
        manifest << "{\n  \"schema\": 1,\n  \"session_id\": " << sessionId
                 << ",\n  \"device_id\": \"" << jsonEscape(summary.volume.stableId)
                 << "\",\n  \"imported\": " << summary.imported
                 << ",\n  \"skipped\": " << summary.skipped << ",\n  \"files\": [\n";
        for (std::size_t index = 0; index < plan.size(); ++index) {
            const auto& entry = plan[index];
            const auto hash = entry.source.contentHash.value_or("");
            auto reportDestination = entry.destinationPath.lexically_relative(request.destinationRoot);
            if (reportDestination.empty()) reportDestination = entry.destinationPath;
            manifest << "    {\"source\": \"" << jsonEscape(utf8Path(entry.source.relativePath))
                     << "\", \"destination\": \"" << jsonEscape(utf8Path(reportDestination))
                     << "\", \"size\": " << entry.source.size << ", \"blake3\": \""
                     << hash << "\", \"disposition\": \"" << dispositionName(entry.disposition) << "\""
                     << ", \"final_state\": \"" << finalStates[index] << "\"}"
                     << (index + 1 == plan.size() ? "\n" : ",\n");
            if (!hash.empty()) checksums << hash << "  " << utf8Path(reportDestination) << '\n';
        }
        manifest << "  ]\n}\n";
        manifest.flush();
        checksums.flush();
        if (!manifest || !checksums) throw std::runtime_error("Unable to flush import report");
    }
    commitReport(manifestPartial, summary.manifestPath);
    commitReport(checksumPartial, summary.checksumPath);
    emit(eventHandler, {.phase=ImportPhase::Complete, .completed=summary.imported,
        .total=summary.discovered, .message="Import complete"});
    catalog.updateImportSessionStats(sessionId, summary.discovered, summary.imported,
        summary.skipped, summary.bytesImported);
    session.complete();
    operation.complete();
    return summary;
}

} // namespace cardingest
