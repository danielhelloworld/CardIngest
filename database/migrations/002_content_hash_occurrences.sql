DROP INDEX IF EXISTS idx_file_hash_lookup;

ALTER TABLE file_hashes RENAME TO file_hashes_v1;

CREATE TABLE file_hashes (
    file_hash_id INTEGER PRIMARY KEY,
    source_file_id INTEGER NOT NULL REFERENCES source_files(source_file_id) ON DELETE CASCADE,
    algorithm TEXT NOT NULL,
    content_hash TEXT NOT NULL,
    file_size INTEGER NOT NULL CHECK(file_size >= 0),
    verified_destination INTEGER NOT NULL DEFAULT 0 CHECK(verified_destination IN (0, 1)),
    UNIQUE(source_file_id, algorithm)
);

INSERT INTO file_hashes(
    file_hash_id, source_file_id, algorithm, content_hash, file_size, verified_destination)
SELECT file_hash_id, source_file_id, algorithm, content_hash, file_size, verified_destination
FROM file_hashes_v1;

DROP TABLE file_hashes_v1;

CREATE INDEX idx_file_hash_lookup
    ON file_hashes(algorithm, content_hash, file_size);
