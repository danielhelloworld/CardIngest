CREATE TABLE projects (
    project_id INTEGER PRIMARY KEY,
    name TEXT NOT NULL COLLATE NOCASE UNIQUE,
    root_path TEXT NOT NULL,
    state TEXT NOT NULL DEFAULT 'ACTIVE' CHECK(state IN ('ACTIVE', 'ARCHIVED')),
    created_utc TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP,
    updated_utc TEXT NOT NULL DEFAULT CURRENT_TIMESTAMP
);

ALTER TABLE import_sessions
    ADD COLUMN project_id INTEGER REFERENCES projects(project_id);

CREATE INDEX idx_import_sessions_project
    ON import_sessions(project_id, session_id);

CREATE INDEX idx_projects_state_updated
    ON projects(state, updated_utc DESC);
