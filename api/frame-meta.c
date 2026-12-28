#include "frame-meta.h"
#include <string.h>

static GQuark frame_error(void) { return g_quark_from_static_string("rkrobot-camera-frame-error"); }

static gboolean fail(GError **error, const gchar *message)
{
    g_set_error_literal(error, frame_error(), 1, message);
    return FALSE;
}

static gboolean identity(const gchar *value)
{
    return value && *value && strlen(value) <= 256 && g_utf8_validate(value, -1, NULL);
}

static gboolean valid(const RkrobotCameraFrame *frame, GError **error)
{
    if (!frame || !identity(frame->stream_id) || !identity(frame->stream_epoch) ||
        !identity(frame->config_revision) || !frame->timestamp_origin)
        return fail(error, "missing or invalid frame identity");
    if (g_str_equal(frame->timestamp_origin, "unknown")) {
        if ((frame->clock_id && *frame->clock_id) || frame->timestamp_ns)
            return fail(error, "unknown time must not carry a clock or timestamp");
    } else if (!(g_str_equal(frame->timestamp_origin, "capture") ||
                 g_str_equal(frame->timestamp_origin, "publication")) ||
               !identity(frame->clock_id)) {
        return fail(error, "invalid timestamp origin or clock");
    }
    return TRUE;
}

const GstMetaInfo *rkrobot_camera_frame_meta_register(void)
{
    static gsize registered = 0;
    if (!gst_is_initialized())
        return NULL;
    if (g_once_init_enter(&registered)) {
        const gchar *tags[] = {NULL};
        const GstMetaInfo *info = gst_meta_get_info(RKROBOT_CAMERA_FRAME_META_NAME);
        if (!info)
            info = gst_meta_register_custom(RKROBOT_CAMERA_FRAME_META_NAME, tags, NULL, NULL, NULL);
        g_once_init_leave(&registered, (gsize)info);
    }
    return (const GstMetaInfo *)registered;
}

gboolean rkrobot_camera_frame_meta_add(GstBuffer *buffer, const RkrobotCameraFrame *frame,
                                       GError **error)
{
    if (!buffer || !gst_buffer_is_writable(buffer))
        return fail(error, "frame publication requires a writable buffer");
    if (!valid(frame, error))
        return FALSE;
    if (!rkrobot_camera_frame_meta_register())
        return fail(error, "GStreamer must be initialized");
    if (gst_buffer_get_custom_meta(buffer, RKROBOT_CAMERA_FRAME_META_NAME))
        return fail(error, "frame identity already exists");
    GstCustomMeta *meta = gst_buffer_add_custom_meta(buffer, RKROBOT_CAMERA_FRAME_META_NAME);
    if (!meta)
        return fail(error, "cannot attach frame metadata");
    GstStructure *s = gst_custom_meta_get_structure(meta);
    gst_structure_set(s, "schema_version", G_TYPE_UINT, RKROBOT_CAMERA_FRAME_VERSION, "stream_id",
                      G_TYPE_STRING, frame->stream_id, "stream_epoch", G_TYPE_STRING,
                      frame->stream_epoch, "frame_id", G_TYPE_UINT64, frame->frame_id,
                      "config_revision", G_TYPE_STRING, frame->config_revision, "timestamp_origin",
                      G_TYPE_STRING, frame->timestamp_origin, NULL);
    if (frame->calibration_sha256)
        gst_structure_set(s, "calibration_sha256", G_TYPE_STRING, frame->calibration_sha256, NULL);
    if (!g_str_equal(frame->timestamp_origin, "unknown"))
        gst_structure_set(s, "clock_id", G_TYPE_STRING, frame->clock_id, "timestamp_ns",
                          G_TYPE_UINT64, frame->timestamp_ns, NULL);
    return TRUE;
}

gboolean rkrobot_camera_frame_meta_read(GstBuffer *buffer, RkrobotCameraFrame *frame,
                                        GError **error)
{
    if (!buffer || !frame)
        return fail(error, "buffer and output are required");
    memset(frame, 0, sizeof(*frame));
    GstCustomMeta *meta = gst_buffer_get_custom_meta(buffer, RKROBOT_CAMERA_FRAME_META_NAME);
    if (!meta)
        return fail(error, "frame identity metadata is missing");
    const GstStructure *s = gst_custom_meta_get_structure(meta);
    guint version = 0;
    if (!gst_structure_get_uint(s, "schema_version", &version) ||
        version != RKROBOT_CAMERA_FRAME_VERSION ||
        !gst_structure_get_uint64(s, "frame_id", &frame->frame_id))
        return fail(error, "unsupported schema or invalid frame counter");
    frame->stream_id = gst_structure_get_string(s, "stream_id");
    frame->stream_epoch = gst_structure_get_string(s, "stream_epoch");
    frame->config_revision = gst_structure_get_string(s, "config_revision");
    frame->timestamp_origin = gst_structure_get_string(s, "timestamp_origin");
    frame->calibration_sha256 = gst_structure_get_string(s, "calibration_sha256");
    frame->clock_id = gst_structure_get_string(s, "clock_id");
    if (!frame->timestamp_origin)
        return fail(error, "timestamp origin is missing");
    if (g_str_equal(frame->timestamp_origin, "unknown")) {
        if (gst_structure_has_field(s, "timestamp_ns") || gst_structure_has_field(s, "clock_id"))
            return fail(error, "unknown time must not carry timestamp fields");
    } else if (!gst_structure_get_uint64(s, "timestamp_ns", &frame->timestamp_ns)) {
        return fail(error, "known time requires an unsigned nanosecond timestamp");
    }
    return valid(frame, error);
}
