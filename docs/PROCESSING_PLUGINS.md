# Media processing plug-ins

CardIngest can queue optional processing after an imported video has received its formal name and
the requested import verification policy has passed. Processing failures never roll back or alter a
verified import.

## Built-in adapters

- `ffmpeg.proxy` creates H.264 review proxies in `Proxies/<mirrored library path>/*_proxy.mp4`.
- `gyroflow.stabilize` invokes the official Gyroflow command-line interface and writes results to
  `Processed/Gyroflow/<mirrored library path>/*_stabilized.mp4`.

The adapters do not bundle or dynamically link FFmpeg or Gyroflow. Install the tools separately,
put their executable in `tools` beside CardIngest, add it to `PATH`, or select the executable on the
Processing Queue page. This keeps tool updates independent from CardIngest.
The same page has download buttons that open `https://ffmpeg.org/download.html` and
`https://gyroflow.xyz/download` in the system browser. CardIngest does not download or execute
installers automatically.

## Workflow and safety

1. Analyze an import.
2. Enable proxy creation, Gyroflow stabilization, or both.
3. Select all imported videos, one or more source directories, or individual source files.
4. Start the verified import.
5. Matching jobs are persisted in the library catalog and run only after import verification.

Every processor writes a unique `.partial-<job-id>` file first. A successful, non-empty result is
atomically renamed to its formal output name. Existing outputs are never overwritten. Closing
CardIngest terminates the full child-process tree; interrupted jobs remain visible and can be
explicitly requeued.

Gyroflow needs usable motion metadata and an applicable lens profile/preset. Unsupported footage is
reported as a failed job with the tool's last diagnostic line; the input remains untouched. For
repeatable production results, configure and test a `.gyroflow` preset for each camera/lens setup in
Gyroflow before batch processing.

## Extension boundary

`IProcessingPlugin` is the C++ adapter contract. A plug-in supplies an ID, tool discovery, a safe
argument vector, and progress parsing. CardIngest owns selection, persistence, process containment,
temporary-output commit, retry, and UI reporting. Future denoise, audio normalization, transcode, or
upload adapters can reuse the same durable queue without changing import logic.
