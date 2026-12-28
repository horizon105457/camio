#ifndef RKROBOT_CAMERA_VIDEO_LAYOUT_H
#define RKROBOT_CAMERA_VIDEO_LAYOUT_H

#include <gst/allocators/allocators.h>
#include <gst/video/video.h>

G_BEGIN_DECLS

/* Header-only admission using native objects, not a new frame/wire format.
 * No maps, pixel copies, FD duplication/closing or ownership changes.
 * info describes caps; actual strides/offsets remain in GstVideoMeta.
 * A plane may span several memories. Hardware import support is separate.
 * Logical plane bounds are checked; underlying FD views may alias. This does
 * not establish physical disjointness, pixel immutability or write safety.
 */
static inline gboolean rkrobot_camera_nv12_layout_check(GstBuffer *buffer, const GstCaps *caps,
                                                        gboolean require_dmabuf, GstVideoInfo *info,
                                                        const gchar **reason)
{
#define RKROBOT_LAYOUT_REJECT(message)                                                             \
    do {                                                                                           \
        if (reason)                                                                                \
            *reason = (message);                                                                   \
        return FALSE;                                                                              \
    } while (0)
    if (reason)
        *reason = NULL;
    if (!buffer || !caps || !info || !gst_caps_is_fixed(caps) ||
        !gst_video_info_from_caps(info, caps) ||
        GST_VIDEO_INFO_FORMAT(info) != GST_VIDEO_FORMAT_NV12 || GST_VIDEO_INFO_WIDTH(info) <= 0 ||
        GST_VIDEO_INFO_HEIGHT(info) <= 0)
        RKROBOT_LAYOUT_REJECT("expected fixed linear NV12 caps");
    const GstStructure *structure = gst_caps_get_structure(caps, 0);
    if (gst_structure_has_field(structure, "drm-format") ||
        gst_structure_has_field(structure, "modifier"))
        RKROBOT_LAYOUT_REJECT(
            "DRM modifier layouts require a separately supported import contract");
    const guint memories = gst_buffer_n_memory(buffer);
    if (!memories)
        RKROBOT_LAYOUT_REJECT("frame has no memory");
    for (guint i = 0; i < memories; ++i) {
        GstMemory *memory = gst_buffer_peek_memory(buffer, i);
        if (!gst_is_fd_memory(memory) || gst_fd_memory_get_fd(memory) < 0 ||
            (require_dmabuf && !gst_is_dmabuf_memory(memory)))
            RKROBOT_LAYOUT_REJECT("every memory must be FD-backed (DMABUF for live input)");
        gsize base = 0, maximum = 0;
        const gsize size = gst_memory_get_sizes(memory, &base, &maximum);
        if (base > maximum || size > maximum - base)
            RKROBOT_LAYOUT_REJECT("memory view exceeds its native allocation");
    }
    const GstVideoMeta *video = gst_buffer_get_video_meta(buffer);
    if (!video || video->format != GST_VIDEO_FORMAT_NV12 || video->n_planes != 2 ||
        video->width != (guint)GST_VIDEO_INFO_WIDTH(info) ||
        video->height != (guint)GST_VIDEO_INFO_HEIGHT(info))
        RKROBOT_LAYOUT_REJECT("missing or caps-incompatible NV12 VideoMeta");
    gsize ends[2];
    const gsize total = gst_buffer_get_size(buffer);
    for (guint plane = 0; plane < video->n_planes; ++plane) {
        /* For NV12, components 0 and 1 identify the Y and interleaved UV planes.
         * Native format geometry includes rounded chroma width for odd sizes. */
        const gsize rows = GST_VIDEO_INFO_COMP_HEIGHT(info, plane);
        const gsize row_bytes = (gsize)GST_VIDEO_INFO_COMP_WIDTH(info, plane) *
                                GST_VIDEO_INFO_COMP_PSTRIDE(info, plane);
        if (video->stride[plane] <= 0 || (gsize)video->stride[plane] < row_bytes || !rows ||
            rows - 1 > (G_MAXSIZE - row_bytes) / (gsize)video->stride[plane])
            RKROBOT_LAYOUT_REJECT("invalid or overflowing linear plane stride");
        const gsize span = (rows - 1) * (gsize)video->stride[plane] + row_bytes;
        if (video->offset[plane] > total || span > total - video->offset[plane])
            RKROBOT_LAYOUT_REJECT("plane exceeds logical buffer bounds");
        guint first = 0, count = 0;
        gsize skip = 0;
        if (!gst_buffer_find_memory(buffer, video->offset[plane], span, &first, &count, &skip) ||
            !count)
            RKROBOT_LAYOUT_REJECT("plane cannot be resolved through native memory ranges");
        ends[plane] = video->offset[plane] + span;
    }
    if (video->offset[0] < ends[1] && video->offset[1] < ends[0])
        RKROBOT_LAYOUT_REJECT("NV12 plane spans overlap");
    return TRUE;
#undef RKROBOT_LAYOUT_REJECT
}

G_END_DECLS
#endif
