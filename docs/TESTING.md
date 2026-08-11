# Testing

Run the automated suite from a configured build directory with `ctest --preset debug`.

The current suite covers classification evidence, recursive scanning and asset grouping, Windows
metadata fallback, safe directory expansion, differential planning, collision naming, copy-state
invariants, official BLAKE3 vectors, SQLite migrations and reopen persistence, recovery from a
verified partial, strict copy/no-overwrite/cancellation behavior, Windows SetupAPI volume identity,
bounded per-device scheduling, and two-pass end-to-end application imports.
It also covers the explicit preflight preview, group-aware normalized naming, file-creation-time
fallback, duplicate-only history counts, report output, and persistent technical logging.

Before release, repeat the smoke matrix with physical SD, SDXC, USB card readers, GoPro, DJI,
Insta360, and at least two camera RAW formats. Include removal during scan, copy, verification, and
immediately after atomic rename. Never use irreplaceable source media for destructive fault tests.
