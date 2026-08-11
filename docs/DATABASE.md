# Database schema and migrations

Each target library owns `.cardingest/catalog.db`. SQLite runs in WAL mode with foreign keys,
`synchronous=FULL`, a five-second busy timeout, and transactional migration application.

Migrations are ordered and recorded in `schema_migrations`:

1. `001_initial.sql` creates devices, profiles, sessions, source files, media assets, copy jobs,
   hashes, duplicates, directory/naming rules, and application settings.
2. `002_content_hash_occurrences.sql` permits the same content hash to occur on more than one
   source while retaining an indexed global content lookup.
3. `003_copy_job_sessions.sql` links every new copy job to its import session.
4. `004_media_inventory_and_session_stats.sql` persists capture-time provenance/confidence,
   camera/video properties, asset-group primaries, duplicate occurrences, and session counters.
5. `005_projects.sql` adds first-class project workspaces and links each new import session to its
   project while preserving sessions created by earlier versions.

Never edit an applied migration. Add a new numbered SQL file and test both a fresh database and an
upgrade from the previous schema. The portable package keeps these files under
`database/migrations` beside the executables.
