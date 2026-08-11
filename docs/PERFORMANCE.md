# Local performance baseline

Recorded 2026-08-10 with the MSVC Release preset on Windows 11 Pro, Intel Core i7-11370H,
Samsung 980 NVMe workspace storage. Source and destination were on the same physical NVMe, so
these numbers are a repeatable software baseline, not an SD-card claim.

Command:

```powershell
cardingest-benchmark.exe 64 500 .\out\benchmark-release
```

| Measurement | Result |
|---|---:|
| Large sequential BLAKE3 | 122.61 MiB/s |
| Fast durable copy | 67.59 MiB/s |
| Strict durable copy plus independent verify | 8.12 MiB/s |
| 500 × 64 KiB hash, concurrency 1 | 10.51 MiB/s |
| 500 × 64 KiB hash, concurrency 2 | 38.08 MiB/s |
| 500 × 64 KiB hash, concurrency 4 | 60.95 MiB/s |

`FlushFileBuffers` is included, and strict mode includes the second destination read. The same-disk
strict result is therefore dominated by durable write latency and contention. The small-file result
supports bounded concurrency on SSD/NVMe, while CardIngest keeps a single sequential stream per
source device by default. Physical-card release testing must record reader, card, source bus,
destination disk, thermal state, and verification mode.

`ImportScheduler` serializes every physical source identity. It can additionally serialize a
shared rotational destination identity; SSD/NVMe callers may allow destination concurrency while
remaining inside the bounded worker pool. This policy is covered by deterministic scheduler tests.

The benchmark JSON is printed to stdout. Arguments are large-file MiB, small-file count, and an
optional workspace directory. It never enables unbuffered I/O or modifies user media.
