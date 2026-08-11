# Requirements audit

This audit records the implemented acceptance surface for CardIngest 0.1.0. The user's later
instruction replaced Qt/QML with a no-Qt native Windows UI; plugins and Gyroflow remain excluded.

## Product and backend

- Win32 `WM_DEVICECHANGE` monitoring covers arrival, removal pending, removal, and topology change.
- SetupAPI and storage IOCTL inspection record stable volume/device identity, label, serial-derived
  ID, capacity/free space, file system, bus, manufacturer, and product.
- Evidence-based classifiers cover GoPro, DJI, Sony, Canon, Nikon, Insta360, generic DCIM, audio,
  drone, camera, action camera, and unknown media. UI shows model/confidence; corrections and
  timezones persist as device profiles.
- Cancellable scanning inventories photo, RAW, video, audio, and sidecars. Windows Property System
  metadata is behind `IMetadataProvider`; capture provenance, raw value, confidence, zone status,
  normalized UTC, camera/video properties, and group identity are stored by schema v4.
- Directory templates are safe against traversal, invalid/reserved names, empty fields, Unicode
  truncation, and component overlength. The Windows manifest enables long paths.
- Original filenames are the default. Optional deterministic normalized naming operates on the
  whole RAW/JPEG or MP4/LRV/THM asset group.
- Preflight performs complete BLAKE3 hashing and categorizes NEW, exact/moved duplicates, changed
  source, name collision, and partial work before the user confirms writes.
- Transfers use UUID partials, streaming source BLAKE3, durable flush, source identity recheck,
  optional independent destination BLAKE3, no-overwrite atomic rename, and transactional commit.
- Pause/resume/cancel, device loss, source mutation, insufficient space, destination conflicts,
  tampering, application restart, and verified-partial recovery have explicit safe behavior.
- SQLite 3.53.3 uses WAL, foreign keys, `synchronous=FULL`, busy timeout, numbered migrations,
  session/job/hash/duplicate/media-asset history, and settings/profile persistence.
- Each session exports an atomic JSON manifest, `.blake3` checksum list, and UTF-8 technical log.
- The bounded scheduler serializes physical sources and can serialize a shared mechanical target
  while permitting bounded SSD/NVMe destination concurrency.

## Native UI

- Pure C++ Win32 + Direct2D/DirectWrite; no Qt runtime.
- Device cards, source statistics, correction, target chooser, directory/naming rules, preflight
  plan, strict/fast mode, per-file/overall progress, current/average speed, ETA, pause/resume/cancel,
  completion status, history, verification center, settings, and dark/light themes are operational.
- Per-Monitor V2 rendering and hit testing use the actual window DPI and handle `WM_DPICHANGED`.
  Runtime screenshots were inspected at the host's 150% scale; the same DIP layout covers the
  100/125/150/200% Windows scale matrix, with the remaining physical-monitor matrix listed in the
  manual acceptance checklist.

## Verification performed

- Debug clean build and automated suite: passed.
- Release clean build and automated suite: passed.
- Release GUI startup and real 150% DPI screenshot inspection: passed.
- Portable ZIP extracted outside the build tree: first import copied 3/3; second import copied 0/3.
- Portable catalog, four migrations, reports, technical log, and four license files: present.
- Embedded manifest extraction: Windows compatibility, `asInvoker`, and `longPathAware=true`.
- Release dependency inspection: Windows system DLLs only; MSVC, SQLite, and BLAKE3 are static.

## External manual boundary

No physical SD card, camera, reader, or intentionally failing disk was supplied to this build
environment. The repeatable simulated suite covers the logic and fault contracts; release on new
hardware should still run `docs/MANUAL_CARD_TEST.md`, especially vendor metadata coverage, reader
removal timing, real write-protect behavior, and the 100/125/150/200% multi-monitor matrix.
