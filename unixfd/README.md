# CamIO UnixFD plugin

The LGPL plugin `libgstrkrobotunixfd.so` exports `rkrobotunixfdsink` and
`rkrobotunixfdsrc`. It leaves the distribution's `unixfdsink` and
`unixfdsrc` factories and library intact. Both pairs can load together.
Only the UnixFD extension is compiled from the pinned GStreamer 1.24.2
sources. Use distribution binaries for the GStreamer runtime and other
elements. The native protocol is unchanged.

## Source and license

This directory carries patches, not a bundled GStreamer source tree or
binary. The upstream UnixFD files retain their LGPL-2.0-or-later notices.
The patched plugin is packaged under [LGPL-2.1-or-later](LICENSE).
See [copyright](debian/copyright) for attribution. The parent project's
license does not replace these terms.

Build locally from the pinned source below. If distributing the modified
plugin in a package or image, provide the complete matching patched source,
build and installation scripts, notices and license alongside the binary.
Keep the plugin replaceable. A link to the unmodified upstream archive
alone does not provide the modified source.

## Frame ownership

All clients share the same backing storage. The publisher retains one
buffer reference for each **successful** delivery. A skipped client has no
claim on that frame. Each receiver sends RELEASE only after the last
imported memory of a frame is gone. The last reference across all clients
and local pipeline stages returns the slot to its original pool.

Consume pixels read-only. The private source marks every imported memory
read-only, before restoring metadata. Use GST_MAP_READ. A writable buffer
header does not grant permission to edit the shared pixels. Use a deep
copy or a separate hardware output surface for modifications. Do not
write through a raw FD, mmap or an accelerator, or retain a duplicated
descriptor independently of its GstMemory. An FD can still be O_RDWR.

Keep a sample or memory reference until asynchronous readers have finished.
The private receiver keeps its original connection alive across pipeline
stop while imported memories remain. A real disconnect releases that
peer's references. An external client closing early or passing descriptors
to another process violates this contract. Restrict the socket directory
to trusted clients. Stop readers before shutting down the publisher.

## Flow control

- For latest-frame workloads use `appsink max-buffers=1 drop=true sync=false
  enable-last-sample=false`. A downstream-leaky queue can separate streaming
  threads. Neither can release a sample held by application code.
- There is no configured client count limit. `num-clients` reports the
  current count. The read-only has-outstanding property checks the existing
  peer tables on demand. It cannot determine pool capacity or device health.
  Each successful delivery uses a reference and an FD
  per memory at the receiver, without duplicating the pixel storage.
- `max-inflight` limits unreturned buffers per peer (default 3, minimum 2).
  The sender skips new frames for saturated peers. No pending pixel queue,
  timeout reclamation or forced reuse is involved. A peer can resume on the
  next publication after releasing credit. Consumers must tolerate sequence
  gaps. Do not apply this dropping policy to lossless IMU acquisition.
- Send and receive callbacks are nonblocking. A fragmented release costs at
  most one 16-byte record per dispatch. A partial write ends transmission
  to that peer. Existing references stay until release or disconnect.
- Count distinct buffers held across all readers and local stages in
  each upstream pool. Many readers of one frame occupy one slot, but
  readers holding different frames can still exhaust the pool. CamIO
  does not resize the capture or decoder pool. Measure pool headroom on
  the target, including the next capture and any decoder requirements.

## Socket activation

For an inherited AF_UNIX stream listener set `listen-fd`. The sink uses a
duplicate and never unlinks the manager's path. After two seconds without
clients it stops accepting and posts `camio-idle` on the bus. The owner
must stop the pipeline and exit to allow reactivation. Client connections
and outstanding frames have no expiry timer. Standalone sinks still bind
their own path and stay up until stopped.

## Build and test

Use the 1.24.2 gst-plugins-bad source archive with SHA-256
`448e32787bc82b586c6cb2f81c9a8ef404fea4f77f25566fe06e597a3f59136b`.
From a clean unixfd directory run `sh prepare.sh /path/to/archive.tar.xz`
to extract only `gst/unixfd` and `COPYING` and apply the numbered patches
without fuzz. Build with `make GST_BAD_SOURCE="$PWD"`. The first patch
restores nonzero memory views before metadata parsing. The second gives
both elements private names and implements isolation and lifetime rules.
The third exposes outstanding references for the publisher watchdog.

Install the private plugin on a clean system. It ships no package hooks
and leaves the distribution library untouched. Select rkrobotunixfdsrc
for offset stereo views.

The test `tests/test-isolation.c` uses a fixed eight-slot GstShmAllocator
pool. Run it from a private temporary directory with both plugins available
and each argument in turn (`upstream`, `bounded`, `oversized`). It exercises
shared-memory lifetime and control traffic. It does not measure hardware
DMA performance, device fences or scheduling latency.
