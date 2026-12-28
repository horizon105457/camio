#include "sensor-frame.h"
#include <math.h>
#include <string.h>

typedef struct {
    GstMeta meta;
    RkrobotSensorFrame frame;
    RkrobotImuSample *samples;
} SensorMeta;
typedef struct {
    GstMeta meta;
    RkrobotCaptureIdentity identity;
} CaptureMeta;
static gboolean fail(GError **error, const gchar *message)
{
    g_set_error_literal(error, g_quark_from_static_string("rkrobot-sensor-frame-error"), 1,
                        message);
    return FALSE;
}
static gboolean valid(const RkrobotSensorFrame *f, GError **error)
{
    if (!f || !f->imu || !f->imu_count || f->imu_count > RKROBOT_SENSOR_MAX_IMU_SAMPLES ||
        f->scale_units != RKROBOT_SENSOR_SCALE_VENDOR_UNVERIFIED ||
        !isfinite(f->acceleration_scale) || f->acceleration_scale <= 0 ||
        !isfinite(f->angular_velocity_scale) || f->angular_velocity_scale <= 0)
        return fail(error, "invalid sensor frame header or raw-unit declaration");
    return TRUE;
}
static gboolean sensor_init(GstMeta *m, gpointer params, GstBuffer *buffer)
{
    (void)params;
    (void)buffer;
    SensorMeta *s = (SensorMeta *)m;
    memset(&s->frame, 0, sizeof(s->frame));
    s->samples = NULL;
    return TRUE;
}
static void sensor_free(GstMeta *m, GstBuffer *buffer)
{
    (void)buffer;
    SensorMeta *s = (SensorMeta *)m;
    g_clear_pointer(&s->samples, g_free);
    memset(&s->frame, 0, sizeof(s->frame));
}
static void sensor_clear(GstBuffer *buffer, GstMeta *meta) { sensor_free(meta, buffer); }
static gboolean sensor_transform(GstBuffer *out, GstMeta *m, GstBuffer *in, GQuark type,
                                 gpointer data)
{
    (void)in;
    (void)data;
    if (!GST_META_TRANSFORM_IS_COPY(type))
        return FALSE;
    return rkrobot_sensor_frame_meta_add(out, &((SensorMeta *)m)->frame, NULL);
}
static void put_double(guint8 *out, gdouble value)
{
    guint64 bits;
    G_STATIC_ASSERT(sizeof(gdouble) == sizeof(guint64));
    memcpy(&bits, &value, sizeof(bits));
    GST_WRITE_UINT64_LE(out, bits);
}
static gdouble get_double(const guint8 *in)
{
    guint64 bits = GST_READ_UINT64_LE(in);
    gdouble value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}
static gboolean sensor_serialize(const GstMeta *m, GstByteArrayInterface *data, guint8 *version)
{
    const RkrobotSensorFrame *f = &((const SensorMeta *)m)->frame;
    if (!valid(f, NULL))
        return FALSE;
    guint8 *p = gst_byte_array_interface_append(data, 32 + 16 * f->imu_count);
    if (!p)
        return FALSE;
    *version = 2;
    GST_WRITE_UINT32_LE(p, f->exposure_start_us);
    GST_WRITE_UINT32_LE(p + 4, f->exposure_end_us);
    GST_WRITE_UINT32_LE(p + 8, f->imu_count);
    GST_WRITE_UINT32_LE(p + 12, f->scale_units);
    put_double(p + 16, f->acceleration_scale);
    put_double(p + 24, f->angular_velocity_scale);
    p += 32;
    for (guint32 i = 0; i < f->imu_count; ++i, p += 16) {
        const RkrobotImuSample *s = f->imu + i;
        GST_WRITE_UINT32_LE(p, s->device_time_us);
        for (unsigned j = 0; j < 3; ++j) {
            GST_WRITE_UINT16_LE(p + 4 + 2 * j, (guint16)s->acceleration_raw[j]);
            GST_WRITE_UINT16_LE(p + 10 + 2 * j, (guint16)s->angular_velocity_raw[j]);
        }
    }
    return TRUE;
}
static GstMeta *sensor_deserialize(const GstMetaInfo *info, GstBuffer *buffer, const guint8 *data,
                                   gsize size, guint8 version)
{
    if (version != 2 || size < 32)
        return NULL;
    const guint32 count = GST_READ_UINT32_LE(data + 8);
    if (!count || count > RKROBOT_SENSOR_MAX_IMU_SAMPLES || size != 32 + 16 * count)
        return NULL;
    RkrobotImuSample samples[RKROBOT_SENSOR_MAX_IMU_SAMPLES];
    RkrobotSensorFrame f = {GST_READ_UINT32_LE(data),
                            GST_READ_UINT32_LE(data + 4),
                            get_double(data + 16),
                            get_double(data + 24),
                            (RkrobotSensorScaleUnits)GST_READ_UINT32_LE(data + 12),
                            count,
                            samples};
    const guint8 *p = data + 32;
    for (guint32 i = 0; i < count; ++i, p += 16) {
        samples[i].device_time_us = GST_READ_UINT32_LE(p);
        for (unsigned j = 0; j < 3; ++j) {
            samples[i].acceleration_raw[j] = (gint16)GST_READ_UINT16_LE(p + 4 + 2 * j);
            samples[i].angular_velocity_raw[j] = (gint16)GST_READ_UINT16_LE(p + 10 + 2 * j);
        }
    }
    if (!rkrobot_sensor_frame_meta_add(buffer, &f, NULL))
        return NULL;
    return gst_buffer_get_meta(buffer, info->api);
}
const GstMetaInfo *rkrobot_sensor_frame_meta_register(void)
{
    static gsize registered = 0;
    if (!gst_is_initialized())
        return NULL;
    if (g_once_init_enter(&registered)) {
        const gchar *tags[] = {NULL};
        GType api = gst_meta_api_type_register("RkrobotSensorFrameMetaV2API", tags);
        GstMetaInfo *info =
            gst_meta_info_new(api, RKROBOT_SENSOR_FRAME_META_NAME, sizeof(SensorMeta));
        info->init_func = sensor_init;
        info->free_func = sensor_free;
        info->clear_func = sensor_clear;
        info->transform_func = sensor_transform;
        info->serialize_func = sensor_serialize;
        info->deserialize_func = sensor_deserialize;
        g_once_init_leave(&registered, (gsize)gst_meta_info_register(info));
    }
    return (const GstMetaInfo *)registered;
}
gboolean rkrobot_sensor_frame_meta_add(GstBuffer *buffer, const RkrobotSensorFrame *frame,
                                       GError **error)
{
    if (!buffer || !gst_buffer_is_writable(buffer) || !valid(frame, error))
        return error && *error ? FALSE : fail(error, "writable buffer and valid frame required");
    const GstMetaInfo *info = rkrobot_sensor_frame_meta_register();
    if (!info || gst_buffer_get_meta(buffer, info->api))
        return fail(error, "duplicate sensor meta or GStreamer not initialized");
    SensorMeta *meta = (SensorMeta *)gst_buffer_add_meta(buffer, info, NULL);
    if (!meta)
        return fail(error, "cannot add sensor metadata");
    meta->samples = g_memdup2(frame->imu, frame->imu_count * sizeof(*frame->imu));
    meta->frame = *frame;
    meta->frame.imu = meta->samples;
    return TRUE;
}
gboolean rkrobot_sensor_frame_meta_read(GstBuffer *buffer, RkrobotSensorFrame *frame,
                                        GError **error)
{
    const GstMetaInfo *info = rkrobot_sensor_frame_meta_register();
    if (!buffer || !frame || !info)
        return fail(error, "buffer/output/GStreamer required");
    SensorMeta *m = (SensorMeta *)gst_buffer_get_meta(buffer, info->api);
    if (!m || !valid(&m->frame, error))
        return error && *error ? FALSE : fail(error, "missing sensor metadata");
    *frame = m->frame;
    return TRUE;
}
static gboolean capture_init(GstMeta *m, gpointer params, GstBuffer *buffer)
{
    (void)params;
    (void)buffer;
    memset(&((CaptureMeta *)m)->identity, 0, sizeof(RkrobotCaptureIdentity));
    return TRUE;
}
static gboolean capture_transform(GstBuffer *out, GstMeta *m, GstBuffer *in, GQuark type,
                                  gpointer data)
{
    (void)in;
    (void)data;
    return GST_META_TRANSFORM_IS_COPY(type) &&
           rkrobot_capture_identity_meta_add(out, &((CaptureMeta *)m)->identity, NULL);
}
static gboolean capture_serialize(const GstMeta *m, GstByteArrayInterface *data, guint8 *version)
{
    const RkrobotCaptureIdentity *id = &((const CaptureMeta *)m)->identity;
    guint8 *p = gst_byte_array_interface_append(data, 24);
    if (!p)
        return FALSE;
    *version = 1;
    GST_WRITE_UINT64_LE(p, id->sequence);
    GST_WRITE_UINT64_LE(p + 8, id->pts);
    GST_WRITE_UINT64_LE(p + 16, id->duration);
    return TRUE;
}
static GstMeta *capture_deserialize(const GstMetaInfo *info, GstBuffer *buffer, const guint8 *data,
                                    gsize size, guint8 version)
{
    if (version != 1 || size != 24)
        return NULL;
    RkrobotCaptureIdentity id = {GST_READ_UINT64_LE(data), GST_READ_UINT64_LE(data + 8),
                                 GST_READ_UINT64_LE(data + 16)};
    if (!rkrobot_capture_identity_meta_add(buffer, &id, NULL))
        return NULL;
    return gst_buffer_get_meta(buffer, info->api);
}
const GstMetaInfo *rkrobot_capture_identity_meta_register(void)
{
    static gsize registered = 0;
    if (!gst_is_initialized())
        return NULL;
    if (g_once_init_enter(&registered)) {
        const gchar *tags[] = {NULL};
        GType api = gst_meta_api_type_register("RkrobotCaptureIdentityMetaAPI", tags);
        GstMetaInfo *info =
            gst_meta_info_new(api, RKROBOT_CAPTURE_IDENTITY_META_NAME, sizeof(CaptureMeta));
        info->init_func = capture_init;
        info->transform_func = capture_transform;
        info->serialize_func = capture_serialize;
        info->deserialize_func = capture_deserialize;
        g_once_init_leave(&registered, (gsize)gst_meta_info_register(info));
    }
    return (const GstMetaInfo *)registered;
}
gboolean rkrobot_capture_identity_meta_add(GstBuffer *buffer,
                                           const RkrobotCaptureIdentity *identity, GError **error)
{
    if (!buffer || !gst_buffer_is_writable(buffer) || !identity ||
        identity->sequence == GST_BUFFER_OFFSET_NONE || !GST_CLOCK_TIME_IS_VALID(identity->pts))
        return fail(error, "invalid capture identity");
    const GstMetaInfo *info = rkrobot_capture_identity_meta_register();
    if (!info || gst_buffer_get_meta(buffer, info->api))
        return fail(error, "duplicate capture identity or GStreamer not initialized");
    CaptureMeta *m = (CaptureMeta *)gst_buffer_add_meta(buffer, info, NULL);
    if (!m)
        return fail(error, "cannot attach capture identity");
    m->identity = *identity;
    return TRUE;
}
gboolean rkrobot_capture_identity_meta_read(GstBuffer *buffer, RkrobotCaptureIdentity *identity,
                                            GError **error)
{
    const GstMetaInfo *info = rkrobot_capture_identity_meta_register();
    if (!buffer || !identity || !info)
        return fail(error, "buffer/output/GStreamer required");
    const CaptureMeta *m = (const CaptureMeta *)gst_buffer_get_meta(buffer, info->api);
    if (!m)
        return fail(error, "capture identity not preserved by decoder");
    *identity = m->identity;
    return TRUE;
}
