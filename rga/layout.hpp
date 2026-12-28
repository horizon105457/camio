// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <gst/allocators/gstdmabuf.h>
#include <gst/video/video.h>
#include <array>
#include <cstring>

enum class ImageView { Main, Left, Right, Stereo, Invalid };
inline ImageView image_view(const char *name)
{
    if (!name)
        return ImageView::Invalid;
    if (!strcmp(name, "main"))
        return ImageView::Main;
    if (!strcmp(name, "left"))
        return ImageView::Left;
    if (!strcmp(name, "right"))
        return ImageView::Right;
    if (!strcmp(name, "stereo"))
        return ImageView::Stereo;
    return ImageView::Invalid;
}
struct Geometry {
    guint width = 0, height = 0, output_width = 0, output_height = 0, divisor = 0;
    ImageView view = ImageView::Invalid;
};
inline bool geometry(guint width, guint height, ImageView view, guint divisor, Geometry &result)
{
    if (view == ImageView::Invalid || !divisor || (divisor & (divisor - 1)) || divisor > 8 ||
        width < 160 || width > 8128 || height < 4 || height > 8128)
        return false;
    const guint eye = view == ImageView::Main ? width : width / 2;
    if ((view != ImageView::Main && width % 2) || eye % (16 * divisor) || height % (2 * divisor))
        return false;
    const guint output_width =
        (view == ImageView::Main || view == ImageView::Stereo ? width : eye) / divisor;
    // RGA3 output minimum is 68 pixels; NV12 stride alignment rounds our
    // admitted per-eye width to at least 80. No multi-pass scale fallback.
    if (eye / divisor < 80 || height / divisor < 2)
        return false;
    result = {width, height, output_width, height / divisor, divisor, view};
    return true;
}
struct Region {
    guint source_x, source_y, width, height, destination_x, output_width, output_height;
};
struct ScaleLayout {
    bool split = false, packed = false;
    int y_fd = -1, uv_fd = -1, output_fd = -1;
    guint input_stride = 0, input_rows = 0, output_stride = 0, output_rows = 0, count = 0;
    std::array<Region, 2> regions{};
};
// Resolve each whole plane through native memory ranges, including GstMemory's
// base offset. No map/coalesce/copy or FD ownership change.
inline bool plane(GstBuffer *b, gsize offset, guint stride, guint width, guint rows, int &fd,
                  gsize &physical, guint &memory_index)
{
    if (!rows || stride < width)
        return false;
    const gsize span = gsize(rows - 1) * stride + width;
    guint count = 0;
    gsize skip = 0;
    if (!gst_buffer_find_memory(b, offset, span, &memory_index, &count, &skip) || count != 1)
        return false;
    auto *m = gst_buffer_peek_memory(b, memory_index);
    gsize base = 0, maximum = 0;
    const gsize size = gst_memory_get_sizes(m, &base, &maximum);
    if (!gst_is_dmabuf_memory(m) || skip > size || span > size - skip || base > maximum ||
        size > maximum - base)
        return false;
    fd = gst_dmabuf_memory_get_fd(m);
    physical = base + skip;
    return fd >= 0;
}
inline bool scale_layout(GstBuffer *in, GstBuffer *out, const GstVideoInfo &info, const Geometry &g,
                         ScaleLayout &result)
{
    const auto format = GST_VIDEO_INFO_FORMAT(&info);
    const bool packed = format == GST_VIDEO_FORMAT_YUY2;
    if (!in || !out || (!packed && format != GST_VIDEO_FORMAT_NV12) ||
        gst_buffer_get_video_crop_meta(in) || gst_buffer_get_video_crop_meta(out))
        return false;
    const auto *im = gst_buffer_get_video_meta(in), *om = gst_buffer_get_video_meta(out);
    if (!im || !om || im->format != format || om->format != GST_VIDEO_FORMAT_NV12 ||
        im->n_planes != (packed ? 1u : 2u) || om->n_planes != 2 || im->width != g.width ||
        im->height != g.height || om->width != g.output_width || om->height != g.output_height ||
        im->stride[0] <= 0 || om->stride[0] <= 0 || (!packed && im->stride[1] != im->stride[0]) ||
        om->stride[1] != om->stride[0] || im->stride[0] % 16 || om->stride[0] % 16 ||
        im->stride[0] > 32768 || om->stride[0] > 32768 || gst_buffer_n_memory(out) != 1)
        return false;
    ScaleLayout l{};
    l.packed = packed;
    // The kernel expects vir_w in pixels. GstVideoMeta strides are bytes.
    l.input_stride = im->stride[0] / (packed ? 2 : 1);
    l.output_stride = om->stride[0];
    gsize y = 0, uv = 0, oy = 0, ouv = 0;
    guint yi = 0, ui = 0, oi = 0, oui = 0;
    int output_uv = -1;
    if (!plane(in, im->offset[0], im->stride[0], packed ? 2 * g.width : g.width, g.height, l.y_fd,
               y, yi) ||
        (!packed &&
         !plane(in, im->offset[1], l.input_stride, g.width, g.height / 2, l.uv_fd, uv, ui)) ||
        !plane(out, om->offset[0], l.output_stride, g.output_width, g.output_height, l.output_fd,
               oy, oi) ||
        !plane(out, om->offset[1], l.output_stride, g.output_width, g.output_height / 2, output_uv,
               ouv, oui) ||
        oy != 0 || ouv % l.output_stride || l.output_fd != output_uv)
        return false;
    if (ouv / l.output_stride > 8192)
        return false;
    l.output_rows = ouv / l.output_stride;
    if (l.output_rows < g.output_height || l.output_rows > 8192 || l.output_rows % 2)
        return false;
    guint x = 0, yrow = 0;
    if (packed) {
        if (g.view != ImageView::Main || gst_buffer_n_memory(in) != 1 || y != 0 ||
            l.input_stride % 16)
            return false;
        l.input_rows = g.height;
    } else if (gst_buffer_n_memory(in) == 1 && yi == ui) {
        // A contiguous NV12 allocation with an even top/left ROI. UV base is
        // implicit in the RGA ABI and must be exactly stride * storage rows.
        if (y / l.input_stride > 8192)
            return false;
        x = y % l.input_stride;
        yrow = y / l.input_stride;
        if (x % 2 || yrow % 2 || x + g.width > l.input_stride ||
            uv < gsize(yrow / 2) * l.input_stride + x)
            return false;
        const gsize uv_base = uv - gsize(yrow / 2) * l.input_stride - x;
        if (uv_base % l.input_stride || uv_base / l.input_stride > 8192)
            return false;
        l.input_rows = uv_base / l.input_stride;
        l.uv_fd = -1;
    } else if (gst_buffer_n_memory(in) == 2 && yi == 0 && ui == 1 && y == 0 && uv == 0) {
        // Existing CSI ABI: independent Y/UV allocations, no plane offsets.
        l.split = true;
        gsize base = 0;
        const auto ysize = gst_memory_get_sizes(gst_buffer_peek_memory(in, 0), &base, nullptr);
        if (base || ysize % l.input_stride || ysize / l.input_stride > 8192)
            return false;
        l.input_rows = ysize / l.input_stride;
    } else
        return false;
    if (l.input_rows < yrow + g.height || l.input_rows > 8192 || l.input_rows % 2)
        return false;
    const guint eye = g.view == ImageView::Main ? g.width : g.width / 2;
    const guint start = g.view == ImageView::Right ? eye : 0;
    l.count = g.view == ImageView::Stereo ? 2 : 1;
    for (guint i = 0; i < l.count; ++i)
        l.regions[i] = {x + start + i * eye, yrow,           eye, g.height, i * (eye / g.divisor),
                        eye / g.divisor,     g.output_height};
    result = l;
    return true;
}
