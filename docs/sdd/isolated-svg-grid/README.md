# Isolated SVG grid thumbnails

Files and Viewer use the same File Browser thumbnail provider. Its memory
cache can satisfy an SVG request after a native-path stat. The cache revision
contains device, inode, size, and nanosecond modification and change times.

On a memory miss, the provider passes the requested revision to the decoder.
The decoder opens the native path and asks Images to inspect the SVG in a source
transaction. Only successful inspection allows a thumbnail-cache lookup.
Thumbnails requires an exact revision match and decodes eligible PNG
candidates through the same worker when the verified bundle advertises
`svgCachedPng`. Older bundles decode a disk candidate in a separate fresh
worker. A disk miss renders at the requested pixel bound using the prepared SVG.
SVG policy markers and disk tiers use the shared Thumbnails implementation.

Each grid lazily selects a protected runtime generation on its first SVG
memory miss. A serialized selector identity check refreshes the owner on
replacement. Failure revokes selection for new requests. In-flight requests
hold their leases through cleanup, and the same owner remains disabled after
a cleanup failure. For a mutable bundle, each fresh worker launch retains full
inventory verification.

The decoder checks the descriptor and native path again after worker cleanup
and immediately before committing a PNG. The provider checks the native path
before queued delivery and memory insertion. A successful transaction reporting
a local image reference can use the existing local renderer after resource
revalidation. Linked results bypass both caches so edits to their referenced
images are visible on subsequent requests.

The staged Files and Viewer grid tests use the installed File Browser package
and an explicit Images runtime. Viewer additionally tests disk revisions,
fractional geometry, local references, and retargets before queued delivery.
