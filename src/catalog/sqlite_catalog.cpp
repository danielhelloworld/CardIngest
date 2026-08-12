#include "cardingest/catalog/sqlite_catalog.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iomanip>
#include <map>
#include <sstream>
#include <stdexcept>
#include <string_view>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#endif

namespace cardingest {
namespace {

std::string utf8Path(const std::filesystem::path& path) {
    const auto encoded = path.generic_u8string();
    return {encoded.begin(), encoded.end()};
}

std::filesystem::path pathFromUtf8(const std::string& value) {
    std::u8string encoded;
    encoded.reserve(value.size());
    for (const auto character : value) encoded.push_back(static_cast<char8_t>(character));
    return std::filesystem::path(encoded);
}

class Statement {
public:
    Statement(sqlite3* database, const char* sql) {
        if (sqlite3_prepare_v2(database, sql, -1, &statement_, nullptr) != SQLITE_OK) {
            throw std::runtime_error(sqlite3_errmsg(database));
        }
    }
    ~Statement() { sqlite3_finalize(statement_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    sqlite3_stmt* get() const noexcept { return statement_; }

private:
    sqlite3_stmt* statement_{nullptr};
};

void bindText(sqlite3_stmt* statement, const int index, const std::string& value) {
    if (sqlite3_bind_text(statement, index, value.c_str(), -1, SQLITE_TRANSIENT) != SQLITE_OK) {
        throw std::runtime_error("Failed to bind SQLite text value");
    }
}

void bindInt64(sqlite3_stmt* statement, const int index, const std::int64_t value) {
    if (sqlite3_bind_int64(statement, index, value) != SQLITE_OK) {
        throw std::runtime_error("Failed to bind SQLite integer value");
    }
}

std::string columnText(sqlite3_stmt* statement, const int column) {
    const auto* value = sqlite3_column_text(statement, column);
    return value == nullptr ? std::string{} : reinterpret_cast<const char*>(value);
}

std::string stateName(const CopyState state) {
    switch (state) {
    case CopyState::Discovered: return "DISCOVERED";
    case CopyState::Planned: return "PLANNED";
    case CopyState::Copying: return "COPYING";
    case CopyState::SourceHashed: return "SOURCE_HASHED";
    case CopyState::DestinationVerifying: return "DESTINATION_VERIFYING";
    case CopyState::Verified: return "VERIFIED";
    case CopyState::Committed: return "COMMITTED";
    case CopyState::Paused: return "PAUSED";
    case CopyState::Cancelled: return "CANCELLED";
    case CopyState::Failed: return "FAILED";
    }
    return "FAILED";
}

CopyState parseState(const std::string_view state) {
    if (state == "DISCOVERED") return CopyState::Discovered;
    if (state == "PLANNED") return CopyState::Planned;
    if (state == "COPYING") return CopyState::Copying;
    if (state == "SOURCE_HASHED") return CopyState::SourceHashed;
    if (state == "DESTINATION_VERIFYING") return CopyState::DestinationVerifying;
    if (state == "VERIFIED") return CopyState::Verified;
    if (state == "COMMITTED") return CopyState::Committed;
    if (state == "PAUSED") return CopyState::Paused;
    if (state == "CANCELLED") return CopyState::Cancelled;
    return CopyState::Failed;
}

std::string processingStateName(const ProcessingJobState state) {
    switch (state) {
    case ProcessingJobState::Queued: return "QUEUED";
    case ProcessingJobState::Running: return "RUNNING";
    case ProcessingJobState::Completed: return "COMPLETED";
    case ProcessingJobState::Cancelled: return "CANCELLED";
    case ProcessingJobState::Failed: return "FAILED";
    }
    return "FAILED";
}

ProcessingJobState parseProcessingState(const std::string_view state) {
    if (state == "QUEUED") return ProcessingJobState::Queued;
    if (state == "RUNNING") return ProcessingJobState::Running;
    if (state == "COMPLETED") return ProcessingJobState::Completed;
    if (state == "CANCELLED") return ProcessingJobState::Cancelled;
    return ProcessingJobState::Failed;
}

ProcessingJobRecord processingJobFromStatement(sqlite3_stmt* statement) {
    ProcessingJobRecord record;
    record.jobId = sqlite3_column_int64(statement, 0);
    if (sqlite3_column_type(statement, 1) != SQLITE_NULL) record.sessionId = sqlite3_column_int64(statement, 1);
    record.pluginId = columnText(statement, 2);
    record.inputPath = pathFromUtf8(columnText(statement, 3));
    record.outputPath = pathFromUtf8(columnText(statement, 4));
    record.state = parseProcessingState(columnText(statement, 5));
    record.progress = sqlite3_column_double(statement, 6);
    record.expectedDuration100ns = static_cast<std::uint64_t>(sqlite3_column_int64(statement, 7));
    record.errorDetail = columnText(statement, 8);
    record.createdUtc = columnText(statement, 9);
    record.updatedUtc = columnText(statement, 10);
    return record;
}

std::string categoryName(const DeviceCategory category) {
    switch (category) {
    case DeviceCategory::Camera: return "camera";
    case DeviceCategory::ActionCamera: return "action_camera";
    case DeviceCategory::Drone: return "drone";
    case DeviceCategory::AudioRecorder: return "audio_recorder";
    case DeviceCategory::GenericMedia: return "generic_media";
    case DeviceCategory::Unknown: return "unknown";
    }
    return "unknown";
}

DeviceCategory parseCategory(const std::string_view category) {
    if (category == "camera") return DeviceCategory::Camera;
    if (category == "action_camera") return DeviceCategory::ActionCamera;
    if (category == "drone") return DeviceCategory::Drone;
    if (category == "audio_recorder") return DeviceCategory::AudioRecorder;
    if (category == "generic_media") return DeviceCategory::GenericMedia;
    return DeviceCategory::Unknown;
}

std::string mediaTypeName(const MediaType type) {
    switch (type) {
    case MediaType::Photo: return "photo";
    case MediaType::RawPhoto: return "raw_photo";
    case MediaType::Video: return "video";
    case MediaType::Audio: return "audio";
    case MediaType::Sidecar: return "sidecar";
    case MediaType::Unknown: return "unknown";
    }
    return "unknown";
}

std::string timeSourceName(const TimeSource source) {
    switch (source) {
    case TimeSource::ExifDateTimeOriginal: return "exif_datetime_original";
    case TimeSource::ExifCreateDate: return "exif_create_date";
    case TimeSource::ContainerCreationTime: return "container_creation_time";
    case TimeSource::VendorMetadata: return "vendor_metadata";
    case TimeSource::FileCreationTime: return "file_creation_time";
    case TimeSource::FileModificationTime: return "file_modification_time";
    case TimeSource::Unknown: return "unknown";
    }
    return "unknown";
}

std::string zoneStatusName(const ZoneStatus status) {
    switch (status) {
    case ZoneStatus::ExplicitOffset: return "explicit_offset";
    case ZoneStatus::DeviceDefault: return "device_default";
    case ZoneStatus::Unknown: return "unknown";
    }
    return "unknown";
}

std::string utcText(const std::chrono::system_clock::time_point value) {
    const std::time_t clock = std::chrono::system_clock::to_time_t(value);
    std::tm utc{};
#ifdef _WIN32
    gmtime_s(&utc, &clock);
#else
    gmtime_r(&clock, &utc);
#endif
    std::ostringstream stream;
    stream << std::put_time(&utc, "%Y-%m-%dT%H:%M:%SZ");
    return stream.str();
}

int migrationNumber(const std::filesystem::path& path) {
    const auto stem = path.stem().string();
    const auto separator = stem.find('_');
    const auto prefix = stem.substr(0, separator);
    try {
        return std::stoi(prefix);
    } catch (...) {
        return -1;
    }
}

std::filesystem::path defaultMigrationsDirectory() {
#ifdef _WIN32
    std::wstring executable(32768, L'\0');
    const DWORD length = GetModuleFileNameW(nullptr, executable.data(),
        static_cast<DWORD>(executable.size()));
    if (length > 0 && length < executable.size()) {
        executable.resize(length);
        const auto portable = std::filesystem::path(executable).parent_path() / "database/migrations";
        if (std::filesystem::is_directory(portable)) return portable;
    }
#endif
    const auto working = std::filesystem::current_path() / "database/migrations";
    if (std::filesystem::is_directory(working)) return working;
    throw std::runtime_error("Database migrations directory was not found beside the executable");
}

} // namespace

class SQLiteCatalog::Impl {
public:
    Impl(const std::filesystem::path& databasePath, std::filesystem::path migrationsDirectory) {
        if (sqlite3_libversion_number() < 3051003) {
            throw std::runtime_error("CardIngest requires SQLite 3.51.3 or newer");
        }
        const auto databasePathUtf8 = utf8Path(databasePath);
        const int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_FULLMUTEX;
        if (sqlite3_open_v2(databasePathUtf8.c_str(), &database_, flags, nullptr) != SQLITE_OK) {
            const auto message = database_ ? sqlite3_errmsg(database_) : "Unable to open SQLite database";
            if (database_) sqlite3_close(database_);
            database_ = nullptr;
            throw std::runtime_error(message);
        }
        sqlite3_busy_timeout(database_, 5'000);
        exec("PRAGMA foreign_keys=ON;");
        exec("PRAGMA journal_mode=WAL;");
        exec("PRAGMA synchronous=FULL;");
        exec("CREATE TABLE IF NOT EXISTS schema_migrations("
             "version INTEGER PRIMARY KEY, name TEXT NOT NULL, applied_utc TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP);");

        if (migrationsDirectory.empty()) migrationsDirectory = defaultMigrationsDirectory();
        applyMigrations(migrationsDirectory);
    }

    ~Impl() {
        if (database_) sqlite3_close(database_);
    }

    void exec(const char* sql) const {
        char* error = nullptr;
        if (sqlite3_exec(database_, sql, nullptr, nullptr, &error) != SQLITE_OK) {
            const std::string message = error ? error : "SQLite operation failed";
            sqlite3_free(error);
            throw std::runtime_error(message);
        }
    }

    int scalarInt(const char* sql) const {
        Statement statement(database_, sql);
        if (sqlite3_step(statement.get()) != SQLITE_ROW) throw std::runtime_error("SQLite scalar query failed");
        return sqlite3_column_int(statement.get(), 0);
    }

    std::string scalarText(const char* sql) const {
        Statement statement(database_, sql);
        if (sqlite3_step(statement.get()) != SQLITE_ROW) throw std::runtime_error("SQLite scalar query failed");
        return columnText(statement.get(), 0);
    }

    void applyMigrations(const std::filesystem::path& migrationsDirectory) {
        std::vector<std::filesystem::path> migrations;
        std::error_code error;
        for (const auto& entry : std::filesystem::directory_iterator(migrationsDirectory, error)) {
            if (entry.is_regular_file() && entry.path().extension() == ".sql") migrations.push_back(entry.path());
        }
        if (error) throw std::runtime_error("Unable to enumerate database migrations");
        std::ranges::sort(migrations);

        for (const auto& migration : migrations) {
            const int version = migrationNumber(migration);
            if (version < 0) throw std::runtime_error("Invalid migration filename");
            Statement exists(database_, "SELECT 1 FROM schema_migrations WHERE version=?1;");
            sqlite3_bind_int(exists.get(), 1, version);
            if (sqlite3_step(exists.get()) == SQLITE_ROW) continue;

            std::ifstream stream(migration, std::ios::binary);
            std::ostringstream contents;
            contents << stream.rdbuf();
            if (!stream && !stream.eof()) throw std::runtime_error("Unable to read database migration");

            exec("BEGIN IMMEDIATE;");
            try {
                exec(contents.str().c_str());
                Statement insert(database_,
                    "INSERT INTO schema_migrations(version, name) VALUES(?1, ?2);");
                sqlite3_bind_int(insert.get(), 1, version);
                bindText(insert.get(), 2, migration.filename().string());
                if (sqlite3_step(insert.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(database_));
                exec("COMMIT;");
            } catch (...) {
                try { exec("ROLLBACK;"); } catch (...) {}
                throw;
            }
        }
    }

    sqlite3* database_{nullptr};
};

SQLiteCatalog::SQLiteCatalog(
    std::filesystem::path databasePath,
    std::filesystem::path migrationsDirectory)
    : impl_(std::make_unique<Impl>(databasePath, std::move(migrationsDirectory))) {}

SQLiteCatalog::~SQLiteCatalog() = default;
SQLiteCatalog::SQLiteCatalog(SQLiteCatalog&&) noexcept = default;
SQLiteCatalog& SQLiteCatalog::operator=(SQLiteCatalog&&) noexcept = default;

std::vector<KnownFileRecord> SQLiteCatalog::filesForDevice(const std::string& deviceId) const {
    Statement statement(impl_->database_,
        "SELECT sf.relative_path, sf.size_bytes, sf.modified_ticks, cj.destination_path, "
        "fh.content_hash, cj.state "
        "FROM source_files sf "
        "JOIN copy_jobs cj ON cj.source_file_id=sf.source_file_id "
        "LEFT JOIN file_hashes fh ON fh.source_file_id=sf.source_file_id AND fh.algorithm='BLAKE3-256' "
        "WHERE sf.device_id=?1 ORDER BY cj.copy_job_id DESC;");
    bindText(statement.get(), 1, deviceId);
    std::vector<KnownFileRecord> result;
    while (sqlite3_step(statement.get()) == SQLITE_ROW) {
        KnownFileRecord record;
        record.source.deviceId = deviceId;
        record.source.relativePath = pathFromUtf8(columnText(statement.get(), 0));
        record.source.size = static_cast<std::uint64_t>(sqlite3_column_int64(statement.get(), 1));
        record.source.modifiedTicks = sqlite3_column_int64(statement.get(), 2);
        record.destinationPath = pathFromUtf8(columnText(statement.get(), 3));
        if (sqlite3_column_type(statement.get(), 4) != SQLITE_NULL) {
            record.contentHash = columnText(statement.get(), 4);
            record.source.contentHash = record.contentHash;
        }
        record.state = parseState(columnText(statement.get(), 5));
        result.push_back(std::move(record));
    }
    return result;
}

std::optional<KnownFileRecord> SQLiteCatalog::findByHash(
    const std::string& algorithm,
    const std::string& hash,
    const std::uint64_t size) const {
    Statement statement(impl_->database_,
        "SELECT sf.device_id, sf.relative_path, sf.size_bytes, sf.modified_ticks, cj.destination_path, cj.state "
        "FROM file_hashes fh "
        "JOIN source_files sf ON sf.source_file_id=fh.source_file_id "
        "JOIN copy_jobs cj ON cj.source_file_id=sf.source_file_id "
        "WHERE fh.algorithm=?1 AND fh.content_hash=?2 AND fh.file_size=?3 "
        "ORDER BY cj.copy_job_id DESC LIMIT 1;");
    bindText(statement.get(), 1, algorithm);
    bindText(statement.get(), 2, hash);
    bindInt64(statement.get(), 3, static_cast<std::int64_t>(size));
    if (sqlite3_step(statement.get()) != SQLITE_ROW) return std::nullopt;
    KnownFileRecord record;
    record.source.deviceId = columnText(statement.get(), 0);
    record.source.relativePath = pathFromUtf8(columnText(statement.get(), 1));
    record.source.size = static_cast<std::uint64_t>(sqlite3_column_int64(statement.get(), 2));
    record.source.modifiedTicks = sqlite3_column_int64(statement.get(), 3);
    record.source.contentHash = hash;
    record.destinationPath = pathFromUtf8(columnText(statement.get(), 4));
    record.contentHash = hash;
    record.state = parseState(columnText(statement.get(), 5));
    return record;
}

void SQLiteCatalog::recordCommittedFile(const KnownFileRecord& record, const std::string& algorithm) {
    if (!record.contentHash) throw std::invalid_argument("Committed catalog record requires a content hash");
    impl_->exec("BEGIN IMMEDIATE;");
    try {
        Statement device(impl_->database_, "INSERT OR IGNORE INTO devices(device_id) VALUES(?1);");
        bindText(device.get(), 1, record.source.deviceId);
        if (sqlite3_step(device.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));

        sqlite3_int64 sourceId = 0;
        {
            Statement source(impl_->database_,
                "INSERT INTO source_files(device_id, relative_path, size_bytes, modified_ticks) "
                "VALUES(?1, ?2, ?3, ?4) "
                "ON CONFLICT(device_id, relative_path, size_bytes, modified_ticks) DO UPDATE SET device_id=excluded.device_id "
                "RETURNING source_file_id;");
            bindText(source.get(), 1, record.source.deviceId);
            bindText(source.get(), 2, utf8Path(record.source.relativePath));
            bindInt64(source.get(), 3, static_cast<std::int64_t>(record.source.size));
            bindInt64(source.get(), 4, record.source.modifiedTicks);
            if (sqlite3_step(source.get()) != SQLITE_ROW) throw std::runtime_error(sqlite3_errmsg(impl_->database_));
            sourceId = sqlite3_column_int64(source.get(), 0);
            if (sqlite3_step(source.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));
        }

        Statement job(impl_->database_,
            "INSERT INTO copy_jobs(source_file_id, destination_path, state, completed_bytes) VALUES(?1, ?2, ?3, ?4);");
        bindInt64(job.get(), 1, sourceId);
        bindText(job.get(), 2, utf8Path(record.destinationPath));
        bindText(job.get(), 3, stateName(record.state));
        bindInt64(job.get(), 4, static_cast<std::int64_t>(record.source.size));
        if (sqlite3_step(job.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));

        Statement hash(impl_->database_,
            "INSERT INTO file_hashes(source_file_id, algorithm, content_hash, file_size, verified_destination) "
            "VALUES(?1, ?2, ?3, ?4, 1) "
            "ON CONFLICT(source_file_id, algorithm) DO UPDATE SET "
            "content_hash=excluded.content_hash, file_size=excluded.file_size, verified_destination=1;");
        bindInt64(hash.get(), 1, sourceId);
        bindText(hash.get(), 2, algorithm);
        bindText(hash.get(), 3, *record.contentHash);
        bindInt64(hash.get(), 4, static_cast<std::int64_t>(record.source.size));
        if (sqlite3_step(hash.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));
        impl_->exec("COMMIT;");
    } catch (...) {
        try { impl_->exec("ROLLBACK;"); } catch (...) {}
        throw;
    }
}

std::int64_t SQLiteCatalog::beginImportSession(
    const VolumeInfo& volume,
    const DeviceClassification& classification,
    const std::filesystem::path& destinationRoot,
    const std::string& projectName,
    const std::filesystem::path& projectRoot) {
    impl_->exec("BEGIN IMMEDIATE;");
    try {
        Statement device(impl_->database_,
            "INSERT INTO devices(device_id, label, file_system, bus_type, capacity_bytes) "
            "VALUES(?1, ?2, ?3, ?4, ?5) ON CONFLICT(device_id) DO UPDATE SET "
            "label=excluded.label, file_system=excluded.file_system, bus_type=excluded.bus_type, "
            "capacity_bytes=excluded.capacity_bytes, last_seen_utc=CURRENT_TIMESTAMP;");
        bindText(device.get(), 1, volume.stableId);
        bindText(device.get(), 2, volume.label);
        bindText(device.get(), 3, volume.fileSystem);
        bindText(device.get(), 4, volume.busType);
        bindInt64(device.get(), 5, static_cast<std::int64_t>(volume.capacityBytes));
        if (sqlite3_step(device.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));

        Statement profile(impl_->database_,
            "INSERT INTO device_profiles(device_id, category, manufacturer, model) VALUES(?1, ?2, ?3, ?4) "
            "ON CONFLICT(device_id) DO UPDATE SET "
            "category=CASE WHEN device_profiles.user_confirmed=1 THEN device_profiles.category ELSE excluded.category END, "
            "manufacturer=CASE WHEN device_profiles.user_confirmed=1 THEN device_profiles.manufacturer ELSE excluded.manufacturer END, "
            "model=CASE WHEN device_profiles.user_confirmed=1 THEN device_profiles.model ELSE excluded.model END;");
        bindText(profile.get(), 1, volume.stableId);
        bindText(profile.get(), 2, categoryName(classification.category));
        bindText(profile.get(), 3, classification.manufacturer);
        bindText(profile.get(), 4, classification.model);
        if (sqlite3_step(profile.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));

        std::optional<std::int64_t> projectId;
        if (!projectName.empty()) {
            Statement project(impl_->database_,
                "INSERT INTO projects(name, root_path, state) VALUES(?1, ?2, 'ACTIVE') "
                "ON CONFLICT(name) DO UPDATE SET root_path=excluded.root_path, state='ACTIVE', "
                "updated_utc=CURRENT_TIMESTAMP;");
            bindText(project.get(), 1, projectName);
            bindText(project.get(), 2, utf8Path(projectRoot));
            if (sqlite3_step(project.get()) != SQLITE_DONE) {
                throw std::runtime_error(sqlite3_errmsg(impl_->database_));
            }
            Statement findProject(impl_->database_, "SELECT project_id FROM projects WHERE name=?1;");
            bindText(findProject.get(), 1, projectName);
            if (sqlite3_step(findProject.get()) != SQLITE_ROW) {
                throw std::runtime_error("Unable to resolve import project");
            }
            projectId = sqlite3_column_int64(findProject.get(), 0);
        }

        Statement session(impl_->database_, projectId ?
            "INSERT INTO import_sessions(device_id, destination_root, state, project_id) "
            "VALUES(?1, ?2, 'RUNNING', ?3);" :
            "INSERT INTO import_sessions(device_id, destination_root, state) VALUES(?1, ?2, 'RUNNING');");
        bindText(session.get(), 1, volume.stableId);
        bindText(session.get(), 2, utf8Path(destinationRoot));
        if (projectId) bindInt64(session.get(), 3, *projectId);
        if (sqlite3_step(session.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));
        const auto id = static_cast<std::int64_t>(sqlite3_last_insert_rowid(impl_->database_));
        impl_->exec("COMMIT;");
        return id;
    } catch (...) {
        try { impl_->exec("ROLLBACK;"); } catch (...) {}
        throw;
    }
}

void SQLiteCatalog::completeImportSession(const std::int64_t sessionId, std::string state) {
    Statement statement(impl_->database_,
        "UPDATE import_sessions SET state=?2, completed_utc=CURRENT_TIMESTAMP WHERE session_id=?1;");
    bindInt64(statement.get(), 1, sessionId);
    bindText(statement.get(), 2, state);
    if (sqlite3_step(statement.get()) != SQLITE_DONE || sqlite3_changes(impl_->database_) != 1) {
        throw std::runtime_error("Unable to complete import session");
    }
}

void SQLiteCatalog::updateImportSessionStats(
    const std::int64_t sessionId,
    const std::size_t discovered,
    const std::size_t imported,
    const std::size_t skipped,
    const std::uint64_t importedBytes) {
    Statement statement(impl_->database_,
        "UPDATE import_sessions SET discovered_count=?2, imported_count=?3, skipped_count=?4, "
        "imported_bytes=?5 WHERE session_id=?1;");
    bindInt64(statement.get(), 1, sessionId);
    bindInt64(statement.get(), 2, static_cast<std::int64_t>(discovered));
    bindInt64(statement.get(), 3, static_cast<std::int64_t>(imported));
    bindInt64(statement.get(), 4, static_cast<std::int64_t>(skipped));
    bindInt64(statement.get(), 5, static_cast<std::int64_t>(importedBytes));
    if (sqlite3_step(statement.get()) != SQLITE_DONE || sqlite3_changes(impl_->database_) != 1) {
        throw std::runtime_error("Unable to update import session statistics");
    }
}

void SQLiteCatalog::recordMediaInventory(
    const std::int64_t sessionId,
    const std::string& deviceId,
    const std::span<const MediaFile> files) {
    struct AssetIds { sqlite3_int64 first{0}; sqlite3_int64 primary{0}; };
    std::map<std::string, AssetIds> assets;
    impl_->exec("BEGIN IMMEDIATE;");
    try {
        for (const auto& file : files) {
            Statement source(impl_->database_,
                "INSERT INTO source_files(session_id, device_id, relative_path, size_bytes, modified_ticks, "
                "media_type, capture_time_raw, capture_time_utc, time_source, timezone_status, asset_group_id, "
                "capture_time_epoch_ms, capture_time_confidence, camera_make, camera_model, codec, width, height, "
                "duration_100ns, frame_rate) VALUES(?1, ?2, ?3, ?4, ?5, ?6, ?7, ?8, ?9, ?10, ?11, ?12, ?13, "
                "?14, ?15, ?16, ?17, ?18, ?19, ?20) ON CONFLICT(device_id, relative_path, size_bytes, modified_ticks) "
                "DO UPDATE SET media_type=excluded.media_type, capture_time_raw=excluded.capture_time_raw, "
                "capture_time_utc=excluded.capture_time_utc, time_source=excluded.time_source, "
                "timezone_status=excluded.timezone_status, asset_group_id=excluded.asset_group_id, "
                "capture_time_epoch_ms=excluded.capture_time_epoch_ms, "
                "capture_time_confidence=excluded.capture_time_confidence, camera_make=excluded.camera_make, "
                "camera_model=excluded.camera_model, codec=excluded.codec, width=excluded.width, height=excluded.height, "
                "duration_100ns=excluded.duration_100ns, frame_rate=excluded.frame_rate RETURNING source_file_id;");
            bindInt64(source.get(), 1, sessionId);
            bindText(source.get(), 2, deviceId);
            bindText(source.get(), 3, utf8Path(file.relativePath));
            bindInt64(source.get(), 4, static_cast<std::int64_t>(file.size));
            bindInt64(source.get(), 5, file.modifiedAt.time_since_epoch().count());
            bindText(source.get(), 6, mediaTypeName(file.mediaType));
            if (file.captureTime) {
                bindText(source.get(), 7, file.captureTime->raw);
                if (file.captureTime->normalizedUtc) {
                    bindText(source.get(), 8, utcText(*file.captureTime->normalizedUtc));
                } else if (file.captureTime->zoneStatus == ZoneStatus::ExplicitOffset) {
                    bindText(source.get(), 8, utcText(file.captureTime->value));
                } else {
                    sqlite3_bind_null(source.get(), 8);
                }
                bindText(source.get(), 9, timeSourceName(file.captureTime->source));
                bindText(source.get(), 10, zoneStatusName(file.captureTime->zoneStatus));
                bindInt64(source.get(), 12, std::chrono::duration_cast<std::chrono::milliseconds>(
                    file.captureTime->value.time_since_epoch()).count());
                sqlite3_bind_double(source.get(), 13, file.captureTime->confidence);
            } else {
                for (int index : {7, 8, 9, 10, 12}) sqlite3_bind_null(source.get(), index);
                sqlite3_bind_double(source.get(), 13, 0.0);
            }
            if (file.assetGroupId.empty()) sqlite3_bind_null(source.get(), 11);
            else bindText(source.get(), 11, file.assetGroupId);
            bindText(source.get(), 14, file.cameraMake);
            bindText(source.get(), 15, file.cameraModel);
            bindText(source.get(), 16, file.codec);
            if (file.width) bindInt64(source.get(), 17, *file.width); else sqlite3_bind_null(source.get(), 17);
            if (file.height) bindInt64(source.get(), 18, *file.height); else sqlite3_bind_null(source.get(), 18);
            if (file.duration100ns) bindInt64(source.get(), 19, static_cast<std::int64_t>(*file.duration100ns));
            else sqlite3_bind_null(source.get(), 19);
            if (file.frameRate) sqlite3_bind_double(source.get(), 20, *file.frameRate);
            else sqlite3_bind_null(source.get(), 20);
            if (sqlite3_step(source.get()) != SQLITE_ROW) throw std::runtime_error(sqlite3_errmsg(impl_->database_));
            const auto sourceId = sqlite3_column_int64(source.get(), 0);
            if (sqlite3_step(source.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));
            if (!file.assetGroupId.empty()) {
                auto& asset = assets[file.assetGroupId];
                if (asset.first == 0) asset.first = sourceId;
                if (file.mediaType != MediaType::Sidecar && file.mediaType != MediaType::Unknown) {
                    asset.primary = sourceId;
                }
            }
        }
        for (const auto& [groupId, ids] : assets) {
            Statement asset(impl_->database_,
                "INSERT INTO media_assets(session_id, asset_group_id, primary_source_file_id) VALUES(?1, ?2, ?3) "
                "ON CONFLICT(session_id, asset_group_id) DO UPDATE SET "
                "primary_source_file_id=excluded.primary_source_file_id;");
            bindInt64(asset.get(), 1, sessionId);
            bindText(asset.get(), 2, groupId);
            bindInt64(asset.get(), 3, ids.primary == 0 ? ids.first : ids.primary);
            if (sqlite3_step(asset.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));
        }
        impl_->exec("COMMIT;");
    } catch (...) {
        try { impl_->exec("ROLLBACK;"); } catch (...) {}
        throw;
    }
}

void SQLiteCatalog::recordDuplicate(
    const std::int64_t sessionId,
    const SourceIdentity& source,
    const SourceIdentity& canonical,
    std::string kind) {
    const auto findSourceId = [&](const SourceIdentity& identity) -> sqlite3_int64 {
        Statement find(impl_->database_,
            "SELECT source_file_id FROM source_files WHERE device_id=?1 AND relative_path=?2 "
            "AND size_bytes=?3 AND modified_ticks=?4 ORDER BY source_file_id DESC LIMIT 1;");
        bindText(find.get(), 1, identity.deviceId);
        bindText(find.get(), 2, utf8Path(identity.relativePath));
        bindInt64(find.get(), 3, static_cast<std::int64_t>(identity.size));
        bindInt64(find.get(), 4, identity.modifiedTicks);
        if (sqlite3_step(find.get()) != SQLITE_ROW) throw std::runtime_error("Duplicate source is not inventoried");
        return sqlite3_column_int64(find.get(), 0);
    };
    const auto sourceId = findSourceId(source);
    const auto canonicalId = findSourceId(canonical);
    Statement statement(impl_->database_,
        "INSERT OR IGNORE INTO duplicates(session_id, source_file_id, canonical_source_file_id, duplicate_kind) "
        "VALUES(?1, ?2, ?3, ?4);");
    bindInt64(statement.get(), 1, sessionId);
    bindInt64(statement.get(), 2, sourceId);
    bindInt64(statement.get(), 3, canonicalId);
    bindText(statement.get(), 4, kind);
    if (sqlite3_step(statement.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));
}

std::optional<std::string> SQLiteCatalog::importSessionState(const std::int64_t sessionId) const {
    Statement statement(impl_->database_, "SELECT state FROM import_sessions WHERE session_id=?1;");
    bindInt64(statement.get(), 1, sessionId);
    if (sqlite3_step(statement.get()) != SQLITE_ROW) return std::nullopt;
    return columnText(statement.get(), 0);
}

std::vector<ImportSessionRecord> SQLiteCatalog::recentImportSessions(const std::size_t limit) const {
    Statement statement(impl_->database_,
        "SELECT s.session_id, s.device_id, s.destination_root, s.started_utc, "
        "COALESCE(s.completed_utc, ''), s.state, "
        "CASE WHEN s.discovered_count>0 THEN s.discovered_count ELSE COUNT(j.copy_job_id) END, "
        "CASE WHEN s.imported_count>0 THEN s.imported_count ELSE "
        "COUNT(CASE WHEN j.state='COMMITTED' THEN 1 END) END, "
        "CASE WHEN s.imported_bytes>0 THEN s.imported_bytes ELSE "
        "COALESCE(SUM(CASE WHEN j.state='COMMITTED' THEN j.completed_bytes ELSE 0 END), 0) END, "
        "COALESCE(p.name, '') "
        "FROM import_sessions s LEFT JOIN copy_jobs j ON j.session_id=s.session_id "
        "LEFT JOIN projects p ON p.project_id=s.project_id "
        "GROUP BY s.session_id ORDER BY s.session_id DESC LIMIT ?1;");
    bindInt64(statement.get(), 1, static_cast<std::int64_t>(limit));
    std::vector<ImportSessionRecord> records;
    while (sqlite3_step(statement.get()) == SQLITE_ROW) {
        ImportSessionRecord record;
        record.sessionId = sqlite3_column_int64(statement.get(), 0);
        record.deviceId = columnText(statement.get(), 1);
        record.destinationRoot = pathFromUtf8(columnText(statement.get(), 2));
        record.startedUtc = columnText(statement.get(), 3);
        record.completedUtc = columnText(statement.get(), 4);
        record.state = columnText(statement.get(), 5);
        record.fileCount = static_cast<std::uint64_t>(sqlite3_column_int64(statement.get(), 6));
        record.importedFileCount = static_cast<std::uint64_t>(sqlite3_column_int64(statement.get(), 7));
        record.completedBytes = static_cast<std::uint64_t>(sqlite3_column_int64(statement.get(), 8));
        record.projectName = columnText(statement.get(), 9);
        records.push_back(std::move(record));
    }
    return records;
}

std::int64_t SQLiteCatalog::ensureProject(
    const std::string& name,
    const std::filesystem::path& rootPath) {
    if (name.empty() || rootPath.empty()) throw std::invalid_argument("Project name and root are required");
    Statement upsert(impl_->database_,
        "INSERT INTO projects(name, root_path, state) VALUES(?1, ?2, 'ACTIVE') "
        "ON CONFLICT(name) DO UPDATE SET root_path=excluded.root_path, "
        "updated_utc=CURRENT_TIMESTAMP;");
    bindText(upsert.get(), 1, name);
    bindText(upsert.get(), 2, utf8Path(rootPath));
    if (sqlite3_step(upsert.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));
    Statement find(impl_->database_, "SELECT project_id FROM projects WHERE name=?1;");
    bindText(find.get(), 1, name);
    if (sqlite3_step(find.get()) != SQLITE_ROW) throw std::runtime_error("Unable to resolve project");
    return sqlite3_column_int64(find.get(), 0);
}

std::vector<ProjectRecord> SQLiteCatalog::projects(const bool includeArchived) const {
    Statement statement(impl_->database_,
        "SELECT p.project_id, p.name, p.root_path, p.state, p.created_utc, p.updated_utc, "
        "COUNT(s.session_id), COALESCE(SUM(s.imported_count), 0), COALESCE(SUM(s.imported_bytes), 0) "
        "FROM projects p LEFT JOIN import_sessions s ON s.project_id=p.project_id "
        "WHERE (?1=1 OR p.state='ACTIVE') GROUP BY p.project_id "
        "ORDER BY p.state, p.updated_utc DESC, p.name;");
    sqlite3_bind_int(statement.get(), 1, includeArchived ? 1 : 0);
    std::vector<ProjectRecord> records;
    while (sqlite3_step(statement.get()) == SQLITE_ROW) {
        ProjectRecord record;
        record.projectId = sqlite3_column_int64(statement.get(), 0);
        record.name = columnText(statement.get(), 1);
        record.rootPath = pathFromUtf8(columnText(statement.get(), 2));
        record.state = columnText(statement.get(), 3);
        record.createdUtc = columnText(statement.get(), 4);
        record.updatedUtc = columnText(statement.get(), 5);
        record.sessionCount = static_cast<std::uint64_t>(sqlite3_column_int64(statement.get(), 6));
        record.importedFiles = static_cast<std::uint64_t>(sqlite3_column_int64(statement.get(), 7));
        record.importedBytes = static_cast<std::uint64_t>(sqlite3_column_int64(statement.get(), 8));
        records.push_back(std::move(record));
    }
    return records;
}

void SQLiteCatalog::assignImportSessionProject(
    const std::int64_t sessionId,
    const std::optional<std::int64_t> projectId) {
    impl_->exec("BEGIN IMMEDIATE;");
    try {
        std::optional<std::int64_t> previousProjectId;
        {
            Statement current(impl_->database_,
                "SELECT project_id FROM import_sessions WHERE session_id=?1;");
            bindInt64(current.get(), 1, sessionId);
            if (sqlite3_step(current.get()) != SQLITE_ROW) {
                throw std::runtime_error("Import session does not exist");
            }
            if (sqlite3_column_type(current.get(), 0) != SQLITE_NULL) {
                previousProjectId = sqlite3_column_int64(current.get(), 0);
            }
        }
        if (projectId) {
            Statement project(impl_->database_,
                "SELECT 1 FROM projects WHERE project_id=?1 AND state='ACTIVE';");
            bindInt64(project.get(), 1, *projectId);
            if (sqlite3_step(project.get()) != SQLITE_ROW) {
                throw std::runtime_error("Target project is not active");
            }
        }
        Statement update(impl_->database_,
            "UPDATE import_sessions SET project_id=?2 WHERE session_id=?1;");
        bindInt64(update.get(), 1, sessionId);
        if (projectId) bindInt64(update.get(), 2, *projectId);
        else sqlite3_bind_null(update.get(), 2);
        if (sqlite3_step(update.get()) != SQLITE_DONE || sqlite3_changes(impl_->database_) != 1) {
            throw std::runtime_error("Unable to update import session project link");
        }
        Statement touch(impl_->database_,
            "UPDATE projects SET updated_utc=CURRENT_TIMESTAMP WHERE project_id=?1;");
        if (previousProjectId) {
            bindInt64(touch.get(), 1, *previousProjectId);
            if (sqlite3_step(touch.get()) != SQLITE_DONE) {
                throw std::runtime_error(sqlite3_errmsg(impl_->database_));
            }
            sqlite3_reset(touch.get());
            sqlite3_clear_bindings(touch.get());
        }
        if (projectId && projectId != previousProjectId) {
            bindInt64(touch.get(), 1, *projectId);
            if (sqlite3_step(touch.get()) != SQLITE_DONE) {
                throw std::runtime_error(sqlite3_errmsg(impl_->database_));
            }
        }
        impl_->exec("COMMIT;");
    } catch (...) {
        try { impl_->exec("ROLLBACK;"); } catch (...) {}
        throw;
    }
}

void SQLiteCatalog::updateProjectState(
    const std::int64_t projectId,
    std::string state,
    const std::filesystem::path& rootPath) {
    if (state != "ACTIVE" && state != "ARCHIVED") throw std::invalid_argument("Invalid project state");
    Statement statement(impl_->database_,
        "UPDATE projects SET state=?2, root_path=?3, updated_utc=CURRENT_TIMESTAMP WHERE project_id=?1;");
    bindInt64(statement.get(), 1, projectId);
    bindText(statement.get(), 2, state);
    bindText(statement.get(), 3, utf8Path(rootPath));
    if (sqlite3_step(statement.get()) != SQLITE_DONE || sqlite3_changes(impl_->database_) != 1) {
        throw std::runtime_error("Unable to update project state");
    }
}

std::string SQLiteCatalog::defaultDirectoryTemplate() const {
    Statement statement(impl_->database_,
        "SELECT template FROM directory_rules WHERE is_default=1 ORDER BY rule_id LIMIT 1;");
    if (sqlite3_step(statement.get()) != SQLITE_ROW) {
        return "{year}/{date}/{device_type}/{camera_model}/{media_type}";
    }
    return columnText(statement.get(), 0);
}

void SQLiteCatalog::setDefaultDirectoryTemplate(std::string pattern) {
    if (pattern.empty()) throw std::invalid_argument("Directory template cannot be empty");
    impl_->exec("BEGIN IMMEDIATE;");
    try {
        impl_->exec("UPDATE directory_rules SET is_default=0 WHERE is_default=1;");
        Statement statement(impl_->database_,
            "INSERT INTO directory_rules(name, template, is_default) VALUES('User default', ?1, 1) "
            "ON CONFLICT(name) DO UPDATE SET template=excluded.template, is_default=1;");
        bindText(statement.get(), 1, pattern);
        if (sqlite3_step(statement.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));
        impl_->exec("COMMIT;");
    } catch (...) {
        try { impl_->exec("ROLLBACK;"); } catch (...) {}
        throw;
    }
}

std::optional<DeviceProfileRecord> SQLiteCatalog::deviceProfile(const std::string& deviceId) const {
    Statement statement(impl_->database_,
        "SELECT category, manufacturer, model, COALESCE(timezone_id, ''), user_confirmed "
        "FROM device_profiles WHERE device_id=?1;");
    bindText(statement.get(), 1, deviceId);
    if (sqlite3_step(statement.get()) != SQLITE_ROW) return std::nullopt;
    DeviceProfileRecord profile;
    profile.deviceId = deviceId;
    profile.category = parseCategory(columnText(statement.get(), 0));
    profile.manufacturer = columnText(statement.get(), 1);
    profile.model = columnText(statement.get(), 2);
    profile.timezoneId = columnText(statement.get(), 3);
    profile.userConfirmed = sqlite3_column_int(statement.get(), 4) != 0;
    return profile;
}

void SQLiteCatalog::confirmDeviceProfile(const DeviceProfileRecord& profile) {
    Statement device(impl_->database_, "INSERT OR IGNORE INTO devices(device_id) VALUES(?1);");
    bindText(device.get(), 1, profile.deviceId);
    if (sqlite3_step(device.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));
    Statement statement(impl_->database_,
        "INSERT INTO device_profiles(device_id, category, manufacturer, model, timezone_id, user_confirmed) "
        "VALUES(?1, ?2, ?3, ?4, NULLIF(?5, ''), 1) ON CONFLICT(device_id) DO UPDATE SET "
        "category=excluded.category, manufacturer=excluded.manufacturer, model=excluded.model, "
        "timezone_id=excluded.timezone_id, user_confirmed=1;");
    bindText(statement.get(), 1, profile.deviceId);
    bindText(statement.get(), 2, categoryName(profile.category));
    bindText(statement.get(), 3, profile.manufacturer);
    bindText(statement.get(), 4, profile.model);
    bindText(statement.get(), 5, profile.timezoneId);
    if (sqlite3_step(statement.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));
}

std::optional<std::string> SQLiteCatalog::setting(const std::string& key) const {
    Statement statement(impl_->database_,
        "SELECT setting_value FROM application_settings WHERE setting_key=?1;");
    bindText(statement.get(), 1, key);
    if (sqlite3_step(statement.get()) != SQLITE_ROW) return std::nullopt;
    return columnText(statement.get(), 0);
}

void SQLiteCatalog::setSetting(std::string key, std::string value) {
    Statement statement(impl_->database_,
        "INSERT INTO application_settings(setting_key, setting_value) VALUES(?1, ?2) "
        "ON CONFLICT(setting_key) DO UPDATE SET setting_value=excluded.setting_value, "
        "updated_utc=CURRENT_TIMESTAMP;");
    bindText(statement.get(), 1, key);
    bindText(statement.get(), 2, value);
    if (sqlite3_step(statement.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));
}

std::int64_t SQLiteCatalog::beginCopyJob(
    const SourceIdentity& sourceRecord,
    const std::filesystem::path& destinationPath,
    const std::optional<std::int64_t> sessionId) {
    impl_->exec("BEGIN IMMEDIATE;");
    try {
        Statement device(impl_->database_, "INSERT OR IGNORE INTO devices(device_id) VALUES(?1);");
        bindText(device.get(), 1, sourceRecord.deviceId);
        if (sqlite3_step(device.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));

        sqlite3_int64 sourceId = 0;
        {
            Statement source(impl_->database_,
                "INSERT INTO source_files(device_id, relative_path, size_bytes, modified_ticks) "
                "VALUES(?1, ?2, ?3, ?4) "
                "ON CONFLICT(device_id, relative_path, size_bytes, modified_ticks) DO UPDATE SET device_id=excluded.device_id "
                "RETURNING source_file_id;");
            bindText(source.get(), 1, sourceRecord.deviceId);
            bindText(source.get(), 2, utf8Path(sourceRecord.relativePath));
            bindInt64(source.get(), 3, static_cast<std::int64_t>(sourceRecord.size));
            bindInt64(source.get(), 4, sourceRecord.modifiedTicks);
            if (sqlite3_step(source.get()) != SQLITE_ROW) throw std::runtime_error(sqlite3_errmsg(impl_->database_));
            sourceId = sqlite3_column_int64(source.get(), 0);
            if (sqlite3_step(source.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));
        }

        if (sourceRecord.contentHash) {
            Statement hash(impl_->database_,
                "INSERT INTO file_hashes(source_file_id, algorithm, content_hash, file_size, verified_destination) "
                "VALUES(?1, 'BLAKE3-256', ?2, ?3, 0) ON CONFLICT(source_file_id, algorithm) DO UPDATE SET "
                "content_hash=excluded.content_hash, file_size=excluded.file_size;");
            bindInt64(hash.get(), 1, sourceId);
            bindText(hash.get(), 2, *sourceRecord.contentHash);
            bindInt64(hash.get(), 3, static_cast<std::int64_t>(sourceRecord.size));
            if (sqlite3_step(hash.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));
        }

        {
            Statement supersede(impl_->database_,
                "UPDATE copy_jobs SET state='CANCELLED', error_code='superseded', "
                "error_detail='A new copy attempt replaced this incomplete job', "
                "updated_utc=CURRENT_TIMESTAMP WHERE source_file_id=?1 "
                "AND state NOT IN ('COMMITTED', 'CANCELLED');");
            bindInt64(supersede.get(), 1, sourceId);
            if (sqlite3_step(supersede.get()) != SQLITE_DONE) {
                throw std::runtime_error(sqlite3_errmsg(impl_->database_));
            }
        }

        Statement job(impl_->database_,
            "INSERT INTO copy_jobs(source_file_id, destination_path, state, session_id) "
            "VALUES(?1, ?2, 'PLANNED', ?3);");
        bindInt64(job.get(), 1, sourceId);
        bindText(job.get(), 2, utf8Path(destinationPath));
        if (sessionId) bindInt64(job.get(), 3, *sessionId);
        else sqlite3_bind_null(job.get(), 3);
        if (sqlite3_step(job.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));
        const auto jobId = static_cast<std::int64_t>(sqlite3_last_insert_rowid(impl_->database_));
        impl_->exec("COMMIT;");
        return jobId;
    } catch (...) {
        try { impl_->exec("ROLLBACK;"); } catch (...) {}
        throw;
    }
}

void SQLiteCatalog::updateCopyJob(
    const std::int64_t jobId,
    const CopyState state,
    const std::uint64_t completedBytes,
    const std::filesystem::path& temporaryPath,
    std::string errorCode,
    std::string errorDetail) {
    Statement update(impl_->database_,
        "UPDATE copy_jobs SET state=?2, completed_bytes=?3, "
        "temporary_path=CASE WHEN ?4='' THEN temporary_path ELSE ?4 END, "
        "error_code=CASE WHEN ?5='' THEN NULL ELSE ?5 END, "
        "error_detail=CASE WHEN ?6='' THEN NULL ELSE ?6 END, updated_utc=CURRENT_TIMESTAMP "
        "WHERE copy_job_id=?1;");
    bindInt64(update.get(), 1, jobId);
    bindText(update.get(), 2, stateName(state));
    bindInt64(update.get(), 3, static_cast<std::int64_t>(completedBytes));
    bindText(update.get(), 4, utf8Path(temporaryPath));
    bindText(update.get(), 5, errorCode);
    bindText(update.get(), 6, errorDetail);
    if (sqlite3_step(update.get()) != SQLITE_DONE || sqlite3_changes(impl_->database_) != 1) {
        throw std::runtime_error("Unable to update copy job");
    }
}

void SQLiteCatalog::commitCopyJob(
    const std::int64_t jobId,
    const std::string& algorithm,
    const std::string& contentHash,
    const std::uint64_t fileSize,
    const bool destinationHashVerified) {
    impl_->exec("BEGIN IMMEDIATE;");
    try {
        sqlite3_int64 sourceId = 0;
        {
            Statement job(impl_->database_, "SELECT source_file_id FROM copy_jobs WHERE copy_job_id=?1;");
            bindInt64(job.get(), 1, jobId);
            if (sqlite3_step(job.get()) != SQLITE_ROW) throw std::runtime_error("Copy job does not exist");
            sourceId = sqlite3_column_int64(job.get(), 0);
        }
        Statement hash(impl_->database_,
            "INSERT INTO file_hashes(source_file_id, algorithm, content_hash, file_size, verified_destination) "
            "VALUES(?1, ?2, ?3, ?4, ?5) ON CONFLICT(source_file_id, algorithm) DO UPDATE SET "
            "content_hash=excluded.content_hash, file_size=excluded.file_size, "
            "verified_destination=excluded.verified_destination;");
        bindInt64(hash.get(), 1, sourceId);
        bindText(hash.get(), 2, algorithm);
        bindText(hash.get(), 3, contentHash);
        bindInt64(hash.get(), 4, static_cast<std::int64_t>(fileSize));
        sqlite3_bind_int(hash.get(), 5, destinationHashVerified ? 1 : 0);
        if (sqlite3_step(hash.get()) != SQLITE_DONE) throw std::runtime_error(sqlite3_errmsg(impl_->database_));

        Statement jobUpdate(impl_->database_,
            "UPDATE copy_jobs SET state='COMMITTED', completed_bytes=?2, temporary_path=NULL, "
            "error_code=NULL, error_detail=NULL, updated_utc=CURRENT_TIMESTAMP WHERE copy_job_id=?1;");
        bindInt64(jobUpdate.get(), 1, jobId);
        bindInt64(jobUpdate.get(), 2, static_cast<std::int64_t>(fileSize));
        if (sqlite3_step(jobUpdate.get()) != SQLITE_DONE || sqlite3_changes(impl_->database_) != 1) {
            throw std::runtime_error("Unable to commit copy job");
        }
        impl_->exec("COMMIT;");
    } catch (...) {
        try { impl_->exec("ROLLBACK;"); } catch (...) {}
        throw;
    }
}

std::vector<CopyJobRecord> SQLiteCatalog::incompleteCopyJobs(
    const std::optional<std::string> deviceId) const {
    Statement statement(impl_->database_,
        "SELECT cj.copy_job_id, sf.device_id, sf.relative_path, sf.size_bytes, sf.modified_ticks, "
        "cj.destination_path, COALESCE(cj.temporary_path, ''), cj.state, cj.completed_bytes, "
        "COALESCE(cj.error_code, ''), COALESCE(cj.error_detail, ''), fh.content_hash "
        "FROM copy_jobs cj JOIN source_files sf ON sf.source_file_id=cj.source_file_id "
        "LEFT JOIN file_hashes fh ON fh.source_file_id=sf.source_file_id AND fh.algorithm='BLAKE3-256' "
        "WHERE cj.state NOT IN ('COMMITTED', 'CANCELLED') "
        "AND (?1 IS NULL OR sf.device_id=?1) ORDER BY cj.copy_job_id;");
    if (deviceId) bindText(statement.get(), 1, *deviceId);
    else sqlite3_bind_null(statement.get(), 1);
    std::vector<CopyJobRecord> records;
    while (sqlite3_step(statement.get()) == SQLITE_ROW) {
        CopyJobRecord record;
        record.jobId = sqlite3_column_int64(statement.get(), 0);
        record.source.deviceId = columnText(statement.get(), 1);
        record.source.relativePath = pathFromUtf8(columnText(statement.get(), 2));
        record.source.size = static_cast<std::uint64_t>(sqlite3_column_int64(statement.get(), 3));
        record.source.modifiedTicks = sqlite3_column_int64(statement.get(), 4);
        record.destinationPath = pathFromUtf8(columnText(statement.get(), 5));
        record.temporaryPath = pathFromUtf8(columnText(statement.get(), 6));
        record.state = parseState(columnText(statement.get(), 7));
        record.completedBytes = static_cast<std::uint64_t>(sqlite3_column_int64(statement.get(), 8));
        record.errorCode = columnText(statement.get(), 9);
        record.errorDetail = columnText(statement.get(), 10);
        if (sqlite3_column_type(statement.get(), 11) != SQLITE_NULL) {
            record.source.contentHash = columnText(statement.get(), 11);
        }
        records.push_back(std::move(record));
    }
    return records;
}

std::int64_t SQLiteCatalog::enqueueProcessingJob(
    const std::optional<std::int64_t> sessionId,
    std::string pluginId,
    const std::filesystem::path& inputPath,
    const std::filesystem::path& outputPath,
    const std::uint64_t expectedDuration100ns) {
    if (pluginId.empty() || inputPath.empty() || outputPath.empty()) {
        throw std::invalid_argument("Processing job requires plugin, input and output");
    }
    Statement statement(impl_->database_,
        "INSERT INTO processing_jobs(session_id, plugin_id, input_path, output_path, expected_duration_100ns) "
        "VALUES(?1, ?2, ?3, ?4, ?5) ON CONFLICT(plugin_id, input_path, output_path) DO UPDATE SET "
        "session_id=excluded.session_id, expected_duration_100ns=excluded.expected_duration_100ns "
        "RETURNING processing_job_id;");
    if (sessionId) bindInt64(statement.get(), 1, *sessionId);
    else sqlite3_bind_null(statement.get(), 1);
    bindText(statement.get(), 2, pluginId);
    bindText(statement.get(), 3, utf8Path(inputPath));
    bindText(statement.get(), 4, utf8Path(outputPath));
    bindInt64(statement.get(), 5, static_cast<std::int64_t>(expectedDuration100ns));
    if (sqlite3_step(statement.get()) != SQLITE_ROW) throw std::runtime_error("Unable to enqueue processing job");
    return sqlite3_column_int64(statement.get(), 0);
}

std::vector<ProcessingJobRecord> SQLiteCatalog::processingJobs(const std::size_t limit) const {
    Statement statement(impl_->database_,
        "SELECT processing_job_id, session_id, plugin_id, input_path, output_path, state, progress, "
        "expected_duration_100ns, error_detail, created_utc, updated_utc FROM processing_jobs "
        "ORDER BY processing_job_id DESC LIMIT ?1;");
    bindInt64(statement.get(), 1, static_cast<std::int64_t>(limit));
    std::vector<ProcessingJobRecord> result;
    while (sqlite3_step(statement.get()) == SQLITE_ROW) result.push_back(processingJobFromStatement(statement.get()));
    return result;
}

std::optional<ProcessingJobRecord> SQLiteCatalog::nextQueuedProcessingJob() const {
    Statement statement(impl_->database_,
        "SELECT processing_job_id, session_id, plugin_id, input_path, output_path, state, progress, "
        "expected_duration_100ns, error_detail, created_utc, updated_utc FROM processing_jobs "
        "WHERE state='QUEUED' ORDER BY processing_job_id LIMIT 1;");
    if (sqlite3_step(statement.get()) != SQLITE_ROW) return std::nullopt;
    return processingJobFromStatement(statement.get());
}

void SQLiteCatalog::updateProcessingJob(
    const std::int64_t jobId,
    const ProcessingJobState state,
    const double progress,
    std::string errorDetail) {
    Statement statement(impl_->database_,
        "UPDATE processing_jobs SET state=?2, progress=?3, error_detail=?4, "
        "updated_utc=CURRENT_TIMESTAMP WHERE processing_job_id=?1;");
    bindInt64(statement.get(), 1, jobId);
    bindText(statement.get(), 2, processingStateName(state));
    sqlite3_bind_double(statement.get(), 3, std::clamp(progress, 0.0, 1.0));
    bindText(statement.get(), 4, errorDetail);
    if (sqlite3_step(statement.get()) != SQLITE_DONE || sqlite3_changes(impl_->database_) != 1) {
        throw std::runtime_error("Unable to update processing job");
    }
}

void SQLiteCatalog::retryProcessingJob(const std::int64_t jobId) {
    Statement statement(impl_->database_,
        "UPDATE processing_jobs SET state='QUEUED', progress=0.0, error_detail='', "
        "updated_utc=CURRENT_TIMESTAMP WHERE processing_job_id=?1 "
        "AND state IN ('FAILED', 'CANCELLED', 'RUNNING');");
    bindInt64(statement.get(), 1, jobId);
    if (sqlite3_step(statement.get()) != SQLITE_DONE || sqlite3_changes(impl_->database_) != 1) {
        throw std::runtime_error("Only failed, cancelled or interrupted processing jobs can be retried");
    }
}

int SQLiteCatalog::schemaVersion() const {
    return impl_->scalarInt("SELECT COALESCE(MAX(version), 0) FROM schema_migrations;");
}

std::string SQLiteCatalog::journalMode() const {
    return impl_->scalarText("PRAGMA journal_mode;");
}

int SQLiteCatalog::sqliteVersionNumber() const noexcept {
    return sqlite3_libversion_number();
}

} // namespace cardingest
