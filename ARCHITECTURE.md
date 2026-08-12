# Architecture

## Design boundary

CardIngest separates the platform adapter, domain rules, persistence, transfer engine, and UI.
The core libraries do not depend on a UI toolkit. The native Win32 presentation layer consumes
the same C++ services as the CLI and renders with Direct2D/DirectWrite.

## Modules

- `cardingest-domain`: values and stable service interfaces.
- `cardingest-device`: Windows device notifications and volume inspection.
- `cardingest-metadata`: replaceable photo/video metadata providers.
- `cardingest-classifier`: evidence-based media-device classification.
- `cardingest-scanner`: cancellable, read-only media enumeration and asset grouping.
- `cardingest-planner`: directory expansion and content-aware import disposition.
- `cardingest-catalog`: SQLite migrations and the single-writer catalog repository.
- `cardingest-transfer`: partial-file transfer, verification, commit, and recovery.
- `cardingest-recovery`: startup reconciliation for incomplete and post-rename jobs.
- `cardingest-scheduler`: bounded concurrency with one active read per source device.
- `cardingest-processing`: durable external-tool plug-in queue, child-process containment,
  progress parsing, retry, and atomic derived-media commit.
- `cardingest-gui`: native Win32 + Direct2D/DirectWrite presentation.
- `cardingest-application`: shared preview/import orchestration used by both GUI and CLI.

## Decisions

1. Device classification returns evidence and a confidence value; a label alone is never treated
   as authoritative.
2. Capture times retain their origin and timezone status. A timestamp without an offset remains
   timezone-unknown until a device/session default is supplied.
3. Full content hash is the duplicate identity. Path, size, and time are candidate filters only.
4. Destination collisions receive deterministic names. Existing content is not overwritten.
5. Copy state is explicit and validated. `Committed` is terminal and is reachable only through
   `Verified`.
6. External media processors use a narrow adapter contract. They run only after verified import,
   operate on committed destination media, and cannot overwrite sources or existing derivatives.
7. Preview owns the scanned metadata, full source hashes, classification, and plan. Confirmation
   reuses this immutable snapshot; the transfer engine still rechecks source identity before
   commit, avoiding a second scan/hash pass without trusting changed media.
8. SQLite schema v5 inventories media metadata and asset groups, records duplicate occurrences,
   stores discovered/imported/skipped session statistics independently of copy jobs, and treats a
   production project as a first-class entity shared by multiple cards and import sessions.
9. The optional normalized filename is generated once from an asset-group identity, so linked
   primary, RAW/JPEG, proxy, thumbnail, and sidecar files retain one stem.
