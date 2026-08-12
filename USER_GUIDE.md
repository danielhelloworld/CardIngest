# CardIngest user guide

## Start

Run `cardingest-gui.exe`. CardIngest listens for Windows volume arrival and removal events while
the window is open. Internal disks are shown for context but cannot be selected as source cards.

## Import a card

1. Insert an SD card or connect a camera/card reader.
2. Wait for the device card to change from **正在识别** to its detected media type.
3. Select the removable device and choose a destination library folder.
   If Windows did not mount the source as a removable card, use **加入设备** and select its
   media folder manually.
4. Choose **全部导入** or **部分目录**. Partial import accepts one or more folders inside the
   selected source and preserves the source device identity for differential matching.
5. Open **项目管理** in the sidebar and create or select a card-ingest project. A project is the
   long-lived container for an entire production, not a single source folder: multiple cards,
   devices, and import sessions can all be linked to the same project. Media stays in the library's
   normal date/device classification folders; the project association is stored only in SQLite.
6. Select **分析导入**. CardIngest scans, hashes, and displays the counts for new files,
   content duplicates, name conflicts, and the estimated write size.
7. Review the plan and select **开始导入**. Strict BLAKE3 verification is the GUI default.
   Optionally enable **自动转代理**, **Gyroflow 防抖**, or both, then choose all imported videos,
   selected source directories, or individual source files. These jobs start only after the
   matching imported file has passed verification.
8. Keep the card connected until the completion message appears. You may close the application;
   the active operation receives a cancellation request and remains recoverable.

Files are organized by `{year}/{date}/{device_type}/{camera_model}/{media_type}`. Original names
are preserved. Sidecars and proxies remain beside their primary asset. Existing unverified files
are never overwritten.

The **目录规则** page includes full classification, monthly archive, month-and-model,
capture-date, and source-folder presets. Supported time/source variables include `{year}`,
`{month}`, `{day}`, `{date}`, and `{source_folder}`, in addition to device, camera, and media
variables. It can also enable group-aware normalized naming.
The default remains original filenames. The **设置** page selects strict/fast verification,
dark/light theme, and a device timezone. A timezone is applied only to media metadata that lacks
an offset; file-system fallback timestamps are never silently shifted. On a device card, **修正**
cycles the detected device type and saves the confirmed profile in the selected library.

The **校验中心** lists atomically committed JSON manifests and `.blake3` files. The **导入历史**
page reloads completed and failed sessions from SQLite after restart and shows their owning
project. **项目管理** can create/select a project, set the current project, open its directory,
archive it, restore it, and show or hide archived projects. Completed imports can be linked,
re-linked, or removed from the current project from the same page. These operations update only
the software link: they never move, copy, rename, or delete media. Technical events are appended
to `.cardingest/logs/cardingest.log`.

The **处理队列** page shows proxy and stabilization progress, output paths, and failure details.
It auto-detects `ffmpeg.exe` and `Gyroflow.exe`. The download buttons open the official FFmpeg and
Gyroflow download pages in the default browser; after installation, use **设置路径** only when a
tool is still not detected. Failed, cancelled, or interrupted jobs can be requeued. Derived files are written under
`Proxies` and `Processed/Gyroflow`; CardIngest never alters the imported original. Gyroflow footage
must contain supported motion data and have a suitable lens profile or preset.

## Command line

```powershell
cardingest-cli devices
cardingest-cli scan E:\
cardingest-cli import E:\ D:\MediaLibrary
cardingest-cli import E:\ D:\MediaLibrary --fast
cardingest-cli config D:\MediaLibrary naming normalized
cardingest-cli config D:\MediaLibrary template "{year}/{date}/{camera_model}/{media_type}"
cardingest-cli process D:\MediaLibrary enqueue proxy D:\MediaLibrary\2026\Video\clip.mp4
cardingest-cli process D:\MediaLibrary run
cardingest-cli process D:\MediaLibrary status
```

Fast mode verifies destination size; strict mode independently re-reads and hashes the
destination. Do not remove `.cardingest/catalog.db`; it contains device, hash, task, and session
history. Partial files are intentionally visible and must not be renamed manually.
