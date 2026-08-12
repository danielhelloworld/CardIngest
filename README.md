# CardIngest

CardIngest is a Windows-first media card ingestion application. It detects camera media,
plans date-based imports, avoids duplicate content, and commits files only after integrity
verification. Source media is always treated as read-only.

The C++20 backend includes Windows hot-plug and SetupAPI device identity, native media metadata,
asset grouping, evidence-based classification with user correction, two-stage import preview,
manual source enrollment, all/selected-directory import scopes, project workspaces, monthly and
source-aware directory rules, optional group-aware naming, differential planning, embedded SQLite
history, official BLAKE3, durable partial-file transfer, recovery reconciliation, manifests,
technical logs, and bounded per-device scheduling. The desktop shell is native Win32 +
Direct2D/DirectWrite and does not use Qt.

Optional post-import processing uses a durable plug-in queue. Built-in adapters can generate
FFmpeg review proxies or invoke Gyroflow CLI stabilization for all imported videos, selected source
directories, or selected files. Processing begins only after verified import, never overwrites
originals, and writes to separate `Proxies` and `Processed/Gyroflow` trees. See
[`docs/PROCESSING_PLUGINS.md`](docs/PROCESSING_PLUGINS.md).

## Current build

Open a Visual Studio 2022 developer shell, then run:

```powershell
cmake --preset windows-msvc-debug
cmake --build --preset debug
ctest --preset debug
```

Run `cardingest-cli.exe` for automation or `cardingest-gui.exe` for the native desktop shell.
Each Release build automatically refreshes the unpacked `release/CardIngest` application.
ZIP packaging is optional and documented in BUILDING.md.

See [BUILDING.md](BUILDING.md) for using the Build Tools installation directly.

## Safety invariants

- Source files are never opened for write by the application architecture.
- Existing destination files are never overwritten without verified content identity.
- Incomplete transfers use a `.partial-<uuid>` name.
- A formal destination name is created only after the selected verification policy passes.
- Unknown local timestamps are not silently interpreted as UTC.
- Analysis and hashing complete before the GUI asks the user to confirm destination writes.
