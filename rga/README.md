# CamIO RGA

Original plugin code and tests are GPL-3.0-or-later. Build with
rockchip-rga-ioctl-dev. Its unmodified [Apache-2.0 header](https://github.com/airockchip/librga/blob/3f9fd5176be9e1e8d9aec9e1202a0168ff205175/include/rga.h)
provides the ioctl structures. The plugin talks directly to /dev/rga.
It needs no librga shared library. Later public headers omit these structures.

The driver must report 1.3.13. Its format codes use the high byte of
the public format enums. The scale byte encodes horizontal and vertical
average interpolation in separate nibbles, as in the [im2d definitions](https://github.com/airockchip/librga/blob/2b32edcb97b601b25683e2941d888c8515da6d55/include/im2d_type.h).
Before enabling another driver, compare the ioctl values, buffer imports
and request bytes for packed YUY2, contiguous and split NV12. Verify
scaling, cropping and release on hardware. Update the Debian dependency
and runtime check together.

Leave the core mask at zero. The multi-core driver filters engines by
format, geometry and memory constraints. A fixed RGA3 core excludes both
RGA2 engines on RK3576. Keep the ABI dependency until board validation.

### Supported formats

The optional rkrobotrgascale GStreamer transform accepts linear NV12 DMA-BUF
with video metadata. Use view=main for mono or view=stereo, left or right for
side-by-side video. scale-divisor accepts 1, 2, 4 and 8. The transform writes a
new surface even at 1. Put it after frame selection on the encoding branch.
It never modifies the input. The hardware must expose the matching RGA ABI.

For mono packed YUY2 capture use view=main scale-divisor=1. The source
must export one linear DMA-BUF with a zero origin, progressive VideoMeta,
a width divisible by 16, even height and a byte stride divisible by 32.
The kernel receives a pixel stride. UYVY and overlapping outputs are not
accepted. Chroma is subsampled from 4:2:2 to 4:2:0. When no downstream
pool is proposed, GstVideoBufferPool allocates six NV12 destinations from
/dev/dma_heap/system. A synchronous operation holds the capture buffer
until completion, with no CPU pixel map. A raw V4L2 query receives a
two-buffer minimum for this path. Verify actual allocation on hardware.

Offline layout and property tests do not exercise the accelerator.
