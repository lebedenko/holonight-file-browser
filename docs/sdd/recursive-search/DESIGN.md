# Recursive search scheduling and cache

The model owns one scan worker and a separate ranking worker. Changing roots or
hidden mode cancels obsolete foreground work, even when the destination is fresh.
There is no pending root to replay. When the worker finishes, the model checks
the current selection and refresh deadline again. Foreground demand takes
priority over the one-time visible home warmup. A cancelled warmup can resume
when foreground work finishes. Scan and rank serials reject late callbacks.

The scanner distinguishes directory exhaustion from read errors by clearing
`errno` before each `readdir()`. A failed directory open or read makes the
traversal incomplete. Remaining accessible subtrees can still yield results.
Exclusions and unreadable entries remain filtered. Cancellation is checked
separately and discards the outcome.

A complete index stays available while its replacement is built. First scans
can publish batches immediately. A failed scan records a separate retry time,
leaves the last successful completion timestamp intact and exposes a warning.
Only successful visible home scans commit the existing snapshot format.

One cache entry holds the index, completeness, refresh state and missing native
paths for a root and hidden mode. Selecting an entry or publishing an index
moves it to the front of the recency list. Inserting a fifth entry evicts the
least recently used inactive entry. The current selection is protected during
home warmup. A scan or ranking job can temporarily retain an additional index.

## Acceptance

The injected scanner and clock tests cover failure, retry, snapshot restoration,
cancellation, shutdown, mode switches, native filename collisions and eviction.
The installed QML consumer checks highlighting when selection changes without
changing its count.

A release run with twelve synthetic roots of 50,000 paths each reached about
142 MiB RSS after four roots and 147 MiB after twelve. Peak RSS was about 147 MiB.
After destroying the model the process retained about 112 MiB RSS, including
allocator storage. The plateau supports keeping four entries. This bounds the
number of cached indexes. Path count and length still determine their size.

## Shared ranking

The finder passes the file flag only for files. A reversible Latin-1 mapping
of native bytes halves the text storage previously used by hexadecimal IDs.
The snapshot format still stores native relative bytes. Each query captures
an immutable boost map before worker dispatch. A published query travels with
its rows so that a selection during a refresh uses the displayed query.
Folder filtering uses the existing membership contract.

A missing selected root invalidates the cached index. A partially failed
traversal still keeps its last complete index. Snapshot writes group encoded
records into blocks without changing the version, digest or atomic commit.
Verify browser search, native-name round trips, cancellation, cache corruption
and installed Search consumers.
