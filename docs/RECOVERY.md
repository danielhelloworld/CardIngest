# Recovery model

CardIngest never gives an unverified file its final library name. Each transfer is written to a
random `.partial-<uuid>` file, flushed to durable storage, verified, and then renamed atomically.
The SQLite copy job stores the destination, partial path, state, byte checkpoint, source identity,
and expected BLAKE3 hash.

At the next import, recovery reconciliation examines incomplete jobs only for the reinserted
device identity, preventing a different card with a similar relative path from satisfying a job:

1. An existing final destination is committed in the catalog only after size and BLAKE3 match.
2. A full-size partial is independently hashed and atomically renamed when it matches.
3. A short partial is retained and reported as requiring a safe restart.
4. A conflicting destination or corrupt partial is never overwritten or silently deleted.
5. If the source card is missing, the job remains recoverable until the same device returns.

WAL journaling, `synchronous=FULL`, and transactional hash/job updates keep catalog state behind or
equal to filesystem durability. Recovery is therefore idempotent.
