ALTER TABLE copy_jobs
    ADD COLUMN session_id INTEGER REFERENCES import_sessions(session_id);

CREATE INDEX idx_copy_jobs_session
    ON copy_jobs(session_id, copy_job_id);
