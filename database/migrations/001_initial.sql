CREATE TABLE IF NOT EXISTS devices (
    device_id TEXT PRIMARY KEY,
    label TEXT NOT NULL DEFAULT '',
    file_system TEXT NOT NULL DEFAULT '',
    bus_type TEXT NOT NULL DEFAULT '',
    capacity_bytes INTEGER NOT NULL DEFAULT 0,
    last_seen_utc TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP
);

CREATE TABLE IF NOT EXISTS device_profiles (
    profile_id INTEGER PRIMARY KEY,
    device_id TEXT NOT NULL REFERENCES devices(device_id) ON DELETE CASCADE,
    category TEXT NOT NULL,
    manufacturer TEXT NOT NULL DEFAULT '',
    model TEXT NOT NULL DEFAULT '',
    timezone_id TEXT,
    user_confirmed INTEGER NOT NULL DEFAULT 0 CHECK(user_confirmed IN (0, 1)),
    UNIQUE(device_id)
);

CREATE TABLE IF NOT EXISTS import_sessions (
    session_id INTEGER PRIMARY KEY,
    device_id TEXT NOT NULL REFERENCES devices(device_id),
    destination_root TEXT NOT NULL,
    started_utc TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
    completed_utc TEXT,
    state TEXT NOT NULL
);

CREATE TABLE IF NOT EXISTS source_files (
    source_file_id INTEGER PRIMARY KEY,
    session_id INTEGER REFERENCES import_sessions(session_id),
    device_id TEXT NOT NULL REFERENCES devices(device_id),
    relative_path TEXT NOT NULL,
    size_bytes INTEGER NOT NULL CHECK(size_bytes >= 0),
    modified_ticks INTEGER NOT NULL,
    media_type TEXT NOT NULL DEFAULT 'unknown',
    capture_time_raw TEXT,
    capture_time_utc TEXT,
    time_source TEXT,
    timezone_status TEXT,
    asset_group_id TEXT,
    UNIQUE(device_id, relative_path, size_bytes, modified_ticks)
);

CREATE INDEX IF NOT EXISTS idx_source_files_device_path
    ON source_files(device_id, relative_path);

CREATE TABLE IF NOT EXISTS media_assets (
    asset_id INTEGER PRIMARY KEY,
    session_id INTEGER REFERENCES import_sessions(session_id),
    asset_group_id TEXT NOT NULL,
    primary_source_file_id INTEGER REFERENCES source_files(source_file_id),
    UNIQUE(session_id, asset_group_id)
);

CREATE TABLE IF NOT EXISTS copy_jobs (
    copy_job_id INTEGER PRIMARY KEY,
    source_file_id INTEGER NOT NULL REFERENCES source_files(source_file_id) ON DELETE CASCADE,
    destination_path TEXT NOT NULL,
    temporary_path TEXT,
    state TEXT NOT NULL,
    completed_bytes INTEGER NOT NULL DEFAULT 0 CHECK(completed_bytes >= 0),
    error_code TEXT,
    error_detail TEXT,
    updated_utc TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP
);

CREATE INDEX IF NOT EXISTS idx_copy_jobs_source_state
    ON copy_jobs(source_file_id, state);

CREATE TABLE IF NOT EXISTS file_hashes (
    file_hash_id INTEGER PRIMARY KEY,
    source_file_id INTEGER NOT NULL REFERENCES source_files(source_file_id) ON DELETE CASCADE,
    algorithm TEXT NOT NULL,
    content_hash TEXT NOT NULL,
    file_size INTEGER NOT NULL CHECK(file_size >= 0),
    verified_destination INTEGER NOT NULL DEFAULT 0 CHECK(verified_destination IN (0, 1)),
    UNIQUE(source_file_id, algorithm),
    UNIQUE(algorithm, content_hash, file_size)
);

CREATE INDEX IF NOT EXISTS idx_file_hash_lookup
    ON file_hashes(algorithm, content_hash, file_size);

CREATE TABLE IF NOT EXISTS duplicates (
    duplicate_id INTEGER PRIMARY KEY,
    source_file_id INTEGER NOT NULL REFERENCES source_files(source_file_id) ON DELETE CASCADE,
    canonical_source_file_id INTEGER NOT NULL REFERENCES source_files(source_file_id),
    duplicate_kind TEXT NOT NULL,
    detected_utc TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
    UNIQUE(source_file_id, canonical_source_file_id)
);

CREATE TABLE IF NOT EXISTS directory_rules (
    rule_id INTEGER PRIMARY KEY,
    name TEXT NOT NULL UNIQUE,
    template TEXT NOT NULL,
    is_default INTEGER NOT NULL DEFAULT 0 CHECK(is_default IN (0, 1))
);

CREATE TABLE IF NOT EXISTS naming_rules (
    rule_id INTEGER PRIMARY KEY,
    name TEXT NOT NULL UNIQUE,
    template TEXT NOT NULL,
    enabled INTEGER NOT NULL DEFAULT 0 CHECK(enabled IN (0, 1))
);

CREATE TABLE IF NOT EXISTS application_settings (
    setting_key TEXT PRIMARY KEY,
    setting_value TEXT NOT NULL,
    updated_utc TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP
);

INSERT OR IGNORE INTO directory_rules(name, template, is_default)
VALUES ('Default', '{year}/{date}/{device_type}/{camera_model}/{media_type}', 1);

INSERT OR IGNORE INTO naming_rules(name, template, enabled)
VALUES ('Preserve original filename', '{original_name}', 1);

