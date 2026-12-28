#ifndef RKROBOT_CAMERA_FRAME_META_H
#define RKROBOT_CAMERA_FRAME_META_H

#include <gst/gst.h>

G_BEGIN_DECLS

#define RKROBOT_CAMERA_FRAME_VERSION 2
#define RKROBOT_CAMERA_FRAME_META_NAME "RkrobotCameraFrameMetaV2"

/* Strings returned by read() are borrowed from the buffer, not heap copies.
 * timestamp_origin: unknown, capture, or publication. Unknown has no clock/time.
 * Frame config_revision identifies configuration, not measured per-frame 3A.
 */
typedef struct {
    const gchar *stream_id;
    const gchar *stream_epoch;
    guint64 frame_id; /* Source offset extended across 32-bit wraps within this epoch. */
    const gchar *config_revision;
    const gchar *timestamp_origin;
    const gchar *clock_id;
    guint64 timestamp_ns;
    const gchar *calibration_sha256; /* Optional startup file digest, never a path. */
} RkrobotCameraFrame;

/* gst_init() first; register once in both publisher and receiver processes. */
const GstMetaInfo *rkrobot_camera_frame_meta_register(void);

/* Does not copy pixels or take ownership of strings. Buffer must be writable,
 * and must not already contain this meta. No metadata-only rewrite after tee.
 */
gboolean rkrobot_camera_frame_meta_add(GstBuffer *buffer, const RkrobotCameraFrame *frame,
                                       GError **error);
gboolean rkrobot_camera_frame_meta_read(GstBuffer *buffer, RkrobotCameraFrame *frame,
                                        GError **error);

G_END_DECLS
#endif
