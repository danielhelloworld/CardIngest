CREATE TABLE processing_jobs (
    processing_job_id INTEGER PRIMARY KEY,
    session_id INTEGER REFERENCES import_sessions(session_id),
    plugin_id TEXT NOT NULL,
    input_path TEXT NOT NULL,
    output_path TEXT NOT NULL,
    state TEXT NOT NULL DEFAULT 'QUEUED'
        CHECK(state IN ('QUEUED', 'RUNNING', 'COMPLETED', 'CANCELLED', 'FAILED')),
    progress REAL NOT NULL DEFAULT 0.0 CHECK(progress >= 0.0 AND progress <= 1.0),
    expected_duration_100ns INTEGER NOT NULL DEFAULT 0,
    error_detail TEXT NOT NULL DEFAULT '',
    created_utc TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
    updated_utc TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
    UNIQUE(plugin_id, input_path, output_path)
);

CREATE INDEX idx_processing_jobs_state_created
    ON processing_jobs(state, processing_job_id);

CREATE INDEX idx_processing_jobs_session
    ON processing_jobs(session_id, processing_job_id);
