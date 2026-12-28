# CamIO

CamIO publishes Linux camera frames and sensor metadata to local
GStreamer consumers. The ARM64 packages target RK3588. For the hosted
test environment see [Development](#development) and
[Contributing](CONTRIBUTING.md).

- `api/` holds the shared frame ABI, public headers, and the receiver example.
- `stream/` contains capture and optional RTSP. No camera daemon is required.
- `scam/` implements a separate GStreamer source for the stereo USB module.
- `rga/` supplies an optional RK3588 hardware transform.
- `rockchip/` builds the CSI and RKAIQ ISP30 adapter as a separate source package.
- `unixfd/` tracks a separately licensed GStreamer extension and its Debian package.

## License

Original project code, including prior project imports, is licensed under
[GPL-3.0-or-later](LICENSE). See [package notices](debian/copyright).
Third-party terms remain in effect. There is no vendor linking exception.
Original [RGA plugin code](rga/README.md) uses the same grant. Its external
ioctl header retains Apache-2.0. Separate terms apply to
[UnixFD](unixfd/README.md), which retains its LGPL terms. The SCAM plugin reports `GPL` in GStreamer.
The full terms for the original source are in [LICENSE](LICENSE).

The [ISP30 adapter](rockchip/debian/copyright) requires a separate RKAIQ
runtime. The CSI plugin still reports `Proprietary` in GStreamer. This
legacy metadata needs review for the combined distribution. See
[the source notice](rockchip/debian/copyright) for the original adapter
code. Check your rights to use the RKAIQ headers and runtime before
building CSI. Redistribution of the combined plugin and vendor software
has not been cleared here.

## ARM64 source build

Use a [RoboForge](https://github.com/horizon105457/RoboForge) revision
that pins this CamIO commit and provides
`rockchip-rga-ioctl-dev` and the matching kernel ABI. After reviewing
the platform SDK terms, run these commands in the RoboForge checkout.

```sh
./build.sh prepare full
./build.sh build full rk-camio-csi-isp30
```

This recipe produces `rk-camio-csi-isp30` and the `rk-camio-full`
metapackage. To build just the main packages and UnixFD without
the vendor ISP inputs, use `./build.sh build full rk-camio` instead.
Neither command builds the complete system image or requires a camera.

## Install

With the reviewed packages and Rockchip dependencies available to APT,
`apt install rk-camio-full` installs the complete RK3588 runtime. This
metapackage ships with the ISP30 source package so the generic build never
depends on board code. Install `rk-camio` alone for basic capture, or
add individual plugins. Install `rkrobot-camera-dev` separately for headers.
Sensor IQ profiles belong to the board. Installation does not start a stream.

## Debian package checks

One source revision produces three Debian builds. Build the UnixFD plugin
under `unixfd/` with its pinned upstream source, the main packages at the
root, then the ISP30 adapter under `rockchip/` with the camera development
package and RKAIQ headers available. Keep each Debian changelog version.
Copy only the ARM64 debs from these builds into a new directory named
by `OUT`. From the CamIO checkout run

```sh
bash check-debs.sh "$OUT" > "$OUT/SHA256SUMS" &&
(cd "$OUT" && sha256sum --check SHA256SUMS)
```

The check reads the package names and versions from this checkout. It
checks the exact deb set and control fields before printing checksums.
It does not establish that the binaries came from this commit. Keep build
provenance, corresponding sources, patches and license notices with the
release. Review distribution rights before publishing any artifact.

## Capture

Run one foreground publisher per capture node. Create a private runtime directory
for the socket and use a distinct path per stream. The publisher and the USB ROS
driver use an advisory exclusive lock on the opened video node.

- `rk-camio /dev/video0 "$XDG_RUNTIME_DIR/front.sock" 1280 720 30` requests
  NV12 DMA-BUF export on an already configured CSI or USB video node.
  This does not configure the ISP, 3A or the media graph.
- `rk-camio --format MJPEG /dev/video0 "$XDG_RUNTIME_DIR/usb.sock" 1920 1080 30`
  selects frame-aligned UVC JPEG over mmap and the Rockchip mppjpegdec plugin
  from gstreamer1.0-rockchip1. MPP stages compressed data and decodes into
  NV12 DMA-BUF. The internal input identity must survive decoding with the
  same PTS. The publisher restores its offset and removes the internal meta.
- `rk-camio --format YUYV /dev/video0 "$XDG_RUNTIME_DIR/usb.sock" 640 480 30`
  selects packed YUY2 DMA-BUF export and requires rk-camio-rga 0.6 or later.
  RGA3 performs one conversion into the shared NV12 output pool. No CPU
  conversion or subsequent full-frame staging copy is requested.
- `rk-camio /dev/video2 "$XDG_RUNTIME_DIR/stereo.sock" scam` requires the
  optional rkrobot-scam-source plugin and its hardware decoder. This mode
  accepts only the qualified stereo module, not generic MJPEG devices.
- `rk-camio-preview "$XDG_RUNTIME_DIR/front.sock" 8554` optionally serves
  rtsp://127.0.0.1:8554/front/preview via a shared on-demand software encoder.
  Stop consumers before stopping capture.

Publication identity is scoped by a fresh epoch. Publication time uses the
monotonic clock and is not the sensor exposure timestamp. The publisher rejects
non-DMA-BUF memory. CamIO uses rkrobotunixfdsink and rkrobotunixfdsrc.
Consumers share read-only storage and must retain references through the last
hardware read. See the [ownership and pool rules](unixfd/README.md).
There is no configured reader count limit. Use `--max-inflight N` to tune
outstanding frames per reader (default 3). Saturated readers skip new frames
until they return a buffer.

Use the device's supported mode. The CLI accepts MJPG and YUY2 aliases.
There is no automatic software fallback. The two optional [UVC examples](stream/uvc.yaml)
use native source properties and processing elements. Enable only the
chosen entry after selecting a stable device path. Do not pass --format
with a YAML instance or the SCAM preset.

## Named cameras

[cm5.yaml](stream/cm5.yaml) is a trusted administrator example. Copy an
adapted file to `/etc/camio/camera.yaml` and keep it read-only to the service
account. Do not load untrusted pipeline descriptions. Systemd templates
are installed without instances enabled. To operate a configured instance
use `rk-camio@vio.socket` and optionally `rk-camio-preview@vio.service`.
The published endpoint is `/run/camio/vio/video.sock`. The first connection
starts the owner. After the last disconnect it hands the listener back to
systemd after two idle seconds. The socket and media devices use group video.

Both commands accept `--config FILE --instance NAME`. Without systemd the
publisher runs continuously and needs a writable private endpoint directory.
Use either socket activation or the standalone publisher for an instance.
The positional capture and x264 preview presets remain available.

CamIO configuration version 3 borrows the source, processing and stream
structure from the previous service. Version 2 files are rejected. Each
enabled entry selects one source factory and its native GStreamer properties.
Use a camera plugin resolving a V4L2 identity or a source with a device path.
An optional `processing` fragment goes before the NV12 publication boundary.
For a raw node use, for example:

```yaml
config_version: 3
front:
  enabled: true
  source:
    factory: v4l2src
    properties: device=/dev/video0 io-mode=dmabuf
  processing: capsfilter caps=video/x-raw,format=NV12,width=1280,height=720,framerate=30/1
  local: {max_inflight: 3}
```

Optional `initial_controls` use native plugin types. The first DMA-BUF
posts one application message to the GLib main loop. Publication starts
after successful initialization. Sensor settings may take additional frames
to settle. The device plugin reports actual control values and units.
Capture has no external control server. Consumers only open the video socket.

### Frame continuity and recovery

Preserve GST_BUFFER_OFFSET through any processing fragment. The publisher
uses that input sequence for frame_id, including the first published frame
after startup controls. A gap sets DISCONT and counts missing offsets for
the exit summary. Missing, repeated or backward offsets fail the stream.
32-bit counters use forward deltas smaller than half the range. The wire
offset and PTS remain unchanged. GStreamer can generate offsets itself,
so the observed sequence need not equal the kernel dequeue sequence.

For raw v4l2src, a successful ALLOCATION reply without a pool gets a
six-buffer downstream minimum (two default reader windows). CSI uses
capture-buffers instead. Existing downstream pools take precedence.
The driver and v4l2src determine actual capacity. Check layout, granted
buffers and copy-threshold diagnostics on the device. The SCAM compressed
input and MPP output pools keep their own allocation policies.

The publisher checks progress every two seconds. Four empty startup
checks fail. During capture, two empty checks start a lease check. While
a peer holds even one frame, the publisher waits for progress or releases.
This can mask a simultaneous device failure. After the last observed
release it grants a fresh grace period. Five empty checks without loans
end the session with a failure. A client must reconnect to the activated
socket to start a new epoch. A standalone caller must restart the process.
No watchdog thread, pixel queue or automatic restart loop is installed.

### Calibration

Set `calibration` to the absolute path of a read-only site rig, for example
`/etc/camio/calibration/vio/rig.yaml`. Its binding fields are:

```yaml
instance: vio
device: /dev/v4l/by-id/fixture
output: [3840, 1200, 30, 1]
```

Use the same stable device in the source properties and rig. A source
without a device property uses the named site instance. Replace the rig
when replacing hardware or changing sensor crop, optics or alignment.
The output fields are width, height, frame rate numerator and denominator.
CamIO reads the file once at startup and attaches its SHA-256 to frame
metadata only for matching output caps. Reopen the publisher after changes.
The configuration digest is separate. A missing or mismatched binding
allows raw streaming without a calibration claim. The digest identifies
bytes and does not certify measurement quality or physical device identity.
See the [receiver example](api/README.md) for optional digest matching.

The RTSP branch uses the same private reader as other consumers. Its
`stream.pipeline` must end in a payloader named pay0. `take_every` selects
frames before scaling and adjusts the announced frame rate. The CM5 example
requires rk-camio-rga, the Rockchip MPP plugin and the H.264 parser from
gst-plugins-bad. The preview binds to loopback unless explicitly configured
otherwise. It has no authentication. No automatic software fallback is used.

## Development

The [Ubuntu 24.04 checks](.github/workflows/check.yml) build the patched
UnixFD plugin locally and run the native tests without a camera. They do
not exercise CSI, the vendor ISP or hardware acceleration.

Install `rockchip-rga-ioctl-dev` from the matching BSP for local builds.
Build with `make` against GStreamer 1.24, GLib, yaml-cpp and gst-rtsp-server. The root
Makefile uses the in-tree API. Run `make check` with the CamIO UnixFD plugin
and Rockchip mppjpegdec installed. On a host without MPP, run
`make check-host` to omit only the MJPEG decoder pipeline. Both targets load
the in-tree RGA plugin and require UnixFD as described in [unixfd](unixfd/README.md).
`make fixtures` builds the synthetic DMA heap fixture and
test consumers. The optional scripts in `stream/tests/` take a binary directory
and a separate camera-probe executable. They require a system DMA heap,
the CamIO UnixFD plugin, x264, RTP and RTSP plugins. The pool test measures
misses between the first and last observed sequence. Results from a different
sender implementation are not comparable without a fresh run.

## Source history

CamIO brings together the camera-api, camera-scam, rk-camio and
camera-unixfd projects. The [main](debian/copyright),
[Rockchip](rockchip/debian/copyright) and [UnixFD](unixfd/debian/copyright)
package notices describe their origins and third-party terms.
