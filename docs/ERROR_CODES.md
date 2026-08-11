# Error and recovery reference

| Stable code | Meaning | Retryable | Recommended action |
|---|---|---:|---|
| `cancelled` | User, shutdown, or cancellation token stopped work | Yes | Reinsert the same card and start import again. |
| `transfer_error` | An uncategorized transfer failure occurred | Usually | Check the technical message, device connection, and retry. |
| `source_changed` | Source content no longer matches the planned BLAKE3 | Yes | Rescan the card; do not reuse the old plan. |
| `source_io` | A source file could not be opened or read reliably | Yes | Reconnect the same card, check the reader, and rescan. |
| `destination_conflict` | A final path became occupied by unverified content | Yes | Keep the existing file and allow a new deterministic conflict name. |
| `destination_io` | Destination directory, write, flush, or atomic commit failed | Usually | Check access, file locks, disk health, and reconnect the target if needed. |
| `insufficient_space` | Free destination space is smaller than the planned file plus safety margin | Yes | Free space or select a different target and retry. |
| `verification_failed` | Independent destination size or BLAKE3 verification did not match | Yes | Preserve the partial for diagnosis, check storage health, and retry. |
| `corrupt_partial` | A full-size partial failed BLAKE3 or has impossible size | Yes | Preserve for diagnosis or discard explicitly, then restart the file. |
| `source_unavailable` | The device needed by an incomplete job is absent | Yes | Reconnect the same device. |
| `catalog_busy` | SQLite could not acquire its write lock before timeout | Yes | Close another writer and retry; do not copy around the catalog. |

Transfer failures retain a technical message in `copy_jobs.error_detail`. Analysis/import lifecycle
events and failures are also appended to `.cardingest/logs/cardingest.log` with stable
`analysis_*`/`import_*` operation codes. No failure path promotes an unverified partial to a formal
filename.
