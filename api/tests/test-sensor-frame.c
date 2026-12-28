#include "../sensor-frame.h"
#include <string.h>
static RkrobotImuSample samples[2] = {{0xfffffff0u, {-32767, 42, 32767}, {1, -2, 3}},
                                      {0x00000010u, {4, 5, 6}, {-7, 8, -9}}};
static RkrobotSensorFrame fixture(void)
{
    RkrobotSensorFrame f = {
        0xffffffe0u, 0x20u,  .1220703125, .030517578125, RKROBOT_SENSOR_SCALE_VENDOR_UNVERIFIED,
        2,           samples};
    return f;
}
static void roundtrip(void)
{
    GstBuffer *a = gst_buffer_new(), *b = gst_buffer_new();
    GError *error = NULL;
    RkrobotSensorFrame f = fixture(), out;
    g_assert_true(rkrobot_sensor_frame_meta_add(a, &f, &error));
    g_assert_no_error(error);
    GstMeta *meta = gst_buffer_get_meta(a, rkrobot_sensor_frame_meta_register()->api);
    GByteArray *wire = g_byte_array_new();
    guint32 used = 0;
    g_assert_true(gst_meta_serialize_simple(meta, wire));
    g_assert_nonnull(gst_meta_deserialize(b, wire->data, wire->len, &used));
    g_assert_cmpuint(used, ==, wire->len);
    g_assert_true(rkrobot_sensor_frame_meta_read(b, &out, &error));
    g_assert_cmpuint(out.imu_count, ==, 2);
    g_assert_cmpint(out.imu[0].acceleration_raw[0], ==, -32767);
    g_assert_cmpint(out.imu[1].angular_velocity_raw[2], ==, -9);
    g_assert_cmpfloat(out.acceleration_scale, ==, .1220703125);
    g_assert_true(out.imu != samples);
    GstBuffer *copy = gst_buffer_copy(b);
    gst_buffer_unref(a);
    gst_buffer_unref(b);
    g_assert_true(rkrobot_sensor_frame_meta_read(copy, &out, &error));
    g_assert_cmpint(out.imu[0].acceleration_raw[1], ==, 42);
    gst_buffer_unref(copy);
    g_byte_array_unref(wire);
}
static void malformed(void)
{
    const GstMetaInfo *info = rkrobot_sensor_frame_meta_register();
    RkrobotSensorFrame f = fixture();
    GError *error = NULL;
    GstBuffer *b = gst_buffer_new();
    f.imu_count = 65;
    g_assert_false(rkrobot_sensor_frame_meta_add(b, &f, &error));
    g_clear_error(&error);
    f = fixture();
    f.scale_units = 0;
    g_assert_false(rkrobot_sensor_frame_meta_add(b, &f, &error));
    g_clear_error(&error);
    f = fixture();
    g_assert_true(rkrobot_sensor_frame_meta_add(b, &f, &error));
    g_assert_false(rkrobot_sensor_frame_meta_add(b, &f, &error));
    g_clear_error(&error);
    GstBuffer *target = gst_buffer_new();
    guint8 payload[4096] = {0};
    g_assert_null(info->deserialize_func(info, target, payload, sizeof(payload), 2));
    for (gsize size = 0; size < 32; ++size)
        g_assert_null(info->deserialize_func(info, target, payload, size, 2));
    /* Independently specified V2 wire layout. V1 must not be guessed/converted. */
    guint8 v2[48] = {0};
    GST_WRITE_UINT32_LE(v2, 9);
    GST_WRITE_UINT32_LE(v2 + 4, 2);
    GST_WRITE_UINT32_LE(v2 + 8, 1);
    GST_WRITE_UINT32_LE(v2 + 12, RKROBOT_SENSOR_SCALE_VENDOR_UNVERIFIED);
    GST_WRITE_UINT64_LE(v2 + 16, G_GUINT64_CONSTANT(0x3ff0000000000000));
    GST_WRITE_UINT64_LE(v2 + 24, G_GUINT64_CONSTANT(0x4000000000000000));
    GST_WRITE_UINT32_LE(v2 + 32, 0xffffffffu);
    GST_WRITE_UINT16_LE(v2 + 36, 0x8000);
    GST_WRITE_UINT16_LE(v2 + 42, 123);
    g_assert_null(info->deserialize_func(info, target, v2, sizeof(v2), 1));
    g_assert_null(info->deserialize_func(info, target, v2, sizeof(v2) - 1, 2));
    g_assert_nonnull(info->deserialize_func(info, target, v2, sizeof(v2), 2));
    RkrobotSensorFrame decoded;
    g_assert_true(rkrobot_sensor_frame_meta_read(target, &decoded, NULL));
    g_assert_cmpuint(decoded.exposure_start_us, ==, 9);
    g_assert_cmpuint(decoded.exposure_end_us, ==, 2);
    g_assert_cmpuint(decoded.imu[0].device_time_us, ==, 0xffffffffu);
    g_assert_cmpint(decoded.imu[0].acceleration_raw[0], ==, -32768);
    g_assert_cmpint(decoded.imu[0].angular_velocity_raw[0], ==, 123);
    g_assert_cmpfloat(decoded.acceleration_scale, ==, 1.0);
    g_assert_cmpfloat(decoded.angular_velocity_scale, ==, 2.0);
    gst_buffer_unref(target);
    gst_buffer_unref(b);
}
static void unordered_roundtrip(void)
{
    RkrobotImuSample input[3] = {{7, {-1, -1, -1}, {-32768, 0, 1}},
                                 {7, {2, 3, 4}, {5, 6, 7}},
                                 {0, {8, 9, 10}, {11, 12, 13}}};
    RkrobotSensorFrame f = fixture(), out;
    f.imu = input;
    f.imu_count = 3;
    f.exposure_start_us = 10;
    f.exposure_end_us = 0;
    GstBuffer *a = gst_buffer_new(), *b = gst_buffer_new();
    g_assert_true(rkrobot_sensor_frame_meta_add(a, &f, NULL));
    GByteArray *wire = g_byte_array_new();
    guint32 used = 0;
    g_assert_true(gst_meta_serialize_simple(
        gst_buffer_get_meta(a, rkrobot_sensor_frame_meta_register()->api), wire));
    gst_buffer_unref(a);
    g_assert_nonnull(gst_meta_deserialize(b, wire->data, wire->len, &used));
    g_assert_cmpuint(used, ==, wire->len);
    g_assert_true(rkrobot_sensor_frame_meta_read(b, &out, NULL));
    g_assert_cmpuint(out.exposure_start_us, ==, 10);
    g_assert_cmpuint(out.exposure_end_us, ==, 0);
    g_assert_cmpuint(out.imu_count, ==, 3);
    for (guint i = 0; i < 3; ++i) {
        g_assert_cmpuint(out.imu[i].device_time_us, ==, input[i].device_time_us);
        for (guint axis = 0; axis < 3; ++axis) {
            g_assert_cmpint(out.imu[i].acceleration_raw[axis], ==, input[i].acceleration_raw[axis]);
            g_assert_cmpint(out.imu[i].angular_velocity_raw[axis], ==,
                            input[i].angular_velocity_raw[axis]);
        }
    }
    gst_buffer_unref(b);
    g_byte_array_unref(wire);
}
static void capture_copy(void)
{
    GstBuffer *a = gst_buffer_new(), *b = gst_buffer_new();
    GError *error = NULL;
    RkrobotCaptureIdentity id = {0x100000003ULL, 123456789, GST_CLOCK_TIME_NONE}, out;
    g_assert_true(rkrobot_capture_identity_meta_add(a, &id, &error));
    /* Exactly the metadata-only copy used by current native MPP decoder. */
    g_assert_true(gst_buffer_copy_into(
        b, a, GST_BUFFER_COPY_FLAGS | GST_BUFFER_COPY_TIMESTAMPS | GST_BUFFER_COPY_META, 0, 0));
    gst_buffer_unref(a);
    g_assert_true(rkrobot_capture_identity_meta_read(b, &out, &error));
    g_assert_cmpuint(out.sequence, ==, id.sequence);
    g_assert_cmpuint(out.pts, ==, id.pts);
    g_assert_cmpuint(out.duration, ==, GST_CLOCK_TIME_NONE);
    gst_buffer_unref(b);
}
int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    g_test_init(&argc, &argv, NULL);
    g_test_add_func("/sensor-frame/roundtrip-copy-lifetime", roundtrip);
    g_test_add_func("/sensor-frame/reject-malformed", malformed);
    g_test_add_func("/sensor-frame/capture-decoder-copy", capture_copy);
    g_test_add_func("/sensor-frame/unordered-raw-roundtrip", unordered_roundtrip);
    return g_test_run();
}
