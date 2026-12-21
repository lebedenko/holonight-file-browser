# Capturing linked SVG input

The Preview target exports `HolonightFileBrowser/preview/svg_source_capture.h`.
A consumer owns scheduling, runtime selection, cancellation and presentation.
Core has no Images dependency. Passive previews and thumbnails retain their existing paths.

## Capture

One worker owns a move-only `SvgSourceCapture`. Pass an absolute native byte
path and a live atomic cancellation flag to `capture`. Each call releases
previous descriptors. Success pins the parent directory and regular file.
The reader checks the declared and actual length against 10 MiB, reads in
64 KiB chunks and compares device, inode, mode, size and nanosecond mtime
and ctime before and after the read. `bytes()` returns an implicitly shared
copy. The caller may render those bytes through the ordinary isolated API.
This first step permits main-file symlinks for self-contained documents.

## Linked references

After an exclusive local-image rejection, pass the same leased Images client
to `acquire`. The original basename must resolve to the captured identity
under the pinned directory. All linked opens and reopens use nonblocking
`openat2` with `RESOLVE_BENEATH | RESOLVE_NO_SYMLINKS | RESOLVE_NO_XDEV`.
Missing syscall support, special files and failed checks stop acquisition.

Only the isolated Images worker parses XML and enforces the 256 occurrence
limit. The caller checks at most 256 distinct names of up to 1,024 UTF-8 bytes
each, rejecting unsafe components, URL syntax, duplicates, file/directory
conflicts and collisions with the native main name. Each file consumes its
actual length from the remaining 256 MiB combined budget. Before returning
a shared immutable source, reopen every name and the main file and compare
the recorded identities. This detects observed mutations. It cannot provide
an atomic multi-file snapshot or prevent changes after verification.

Runtime failures preserve status and diagnostics with no provider result.
The result carries the outcome and resource reason separately. Only success
includes a source. The consumer must still require a successful isolated
render before publication. No resource descriptors leave the caller.

## Verification

Run the SvgCapture and SvgFiles tests with an explicit Images test runtime.
They cover native path handling, moved ownership across a parent rename,
name and byte limits, cancellation, mutation before revalidation, symlinks,
special files, cross-mount resolution and syscall denial. Exercise the
installed Preview target, QML consumers and Core-only build independently.
