ALTER TABLE source_files ADD COLUMN capture_time_epoch_ms INTEGER;
ALTER TABLE source_files ADD COLUMN capture_time_confidence REAL NOT NULL DEFAULT 0.0;
ALTER TABLE source_files ADD COLUMN camera_make TEXT NOT NULL DEFAULT '';
ALTER TABLE source_files ADD COLUMN camera_model TEXT NOT NULL DEFAULT '';
ALTER TABLE source_files ADD COLUMN codec TEXT NOT NULL DEFAULT '';
ALTER TABLE source_files ADD COLUMN width INTEGER;
ALTER TABLE source_files ADD COLUMN height INTEGER;
ALTER TABLE source_files ADD COLUMN duration_100ns INTEGER;
ALTER TABLE source_files ADD COLUMN frame_rate REAL;

ALTER TABLE import_sessions ADD COLUMN discovered_count INTEGER NOT NULL DEFAULT 0;
ALTER TABLE import_sessions ADD COLUMN imported_count INTEGER NOT NULL DEFAULT 0;
ALTER TABLE import_sessions ADD COLUMN skipped_count INTEGER NOT NULL DEFAULT 0;
ALTER TABLE import_sessions ADD COLUMN imported_bytes INTEGER NOT NULL DEFAULT 0;

CREATE INDEX idx_source_files_session ON source_files(session_id, source_file_id);
CREATE INDEX idx_media_assets_session ON media_assets(session_id, asset_group_id);

ALTER TABLE duplicates RENAME TO duplicates_v1;
CREATE TABLE duplicates (
    duplicate_id INTEGER PRIMARY KEY,
    session_id INTEGER REFERENCES import_sessions(session_id) ON DELETE CASCADE,
    source_file_id INTEGER NOT NULL REFERENCES source_files(source_file_id) ON DELETE CASCADE,
    canonical_source_file_id INTEGER NOT NULL REFERENCES source_files(source_file_id),
    duplicate_kind TEXT NOT NULL,
    detected_utc TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
    UNIQUE(session_id, source_file_id, canonical_source_file_id)
);
INSERT INTO duplicates(duplicate_id, source_file_id, canonical_source_file_id, duplicate_kind, detected_utc)
SELECT duplicate_id, source_file_id, canonical_source_file_id, duplicate_kind, detected_utc
FROM duplicates_v1;
DROP TABLE duplicates_v1;
CREATE INDEX idx_duplicates_detected ON duplicates(detected_utc, duplicate_kind);
