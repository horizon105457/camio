#define _GNU_SOURCE
#include "../sensor-frame.h"
#include "../frame-meta.h"
#include <gst/app/app.h>
#include <gst/allocators/allocators.h>
#include <gst/video/video.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <stdlib.h>
#include <string.h>

/* Visible 4x2 NV12 inside a wider allocation, with a leading image offset. */
enum { STRIDE = 8, Y_OFFSET = 2, UV_OFFSET = 18, STORAGE = 32 };

static const char digest[] = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
static void payload(guint index, RkrobotSensorFrame *f, RkrobotImuSample samples[3])
{
    /* Overlap across every packet; duplicate and non-monotonic within each. */
    const guint32 times[3] = {7, 7, 0};
    memset(samples, 0, 3 * sizeof(*samples));
    for (guint i = 0; i < 3; ++i) {
        samples[i].device_time_us = times[i];
        for (guint axis = 0; axis < 3; ++axis) {
            samples[i].acceleration_raw[axis] = (gint16)(index * 100 + i * 10 + axis);
            samples[i].angular_velocity_raw[axis] = (gint16)(-100 - index * 100 - i * 10 - axis);
        }
    }
    *f = (RkrobotSensorFrame){
        index, 0, .1220703125, .030517578125, RKROBOT_SENSOR_SCALE_VENDOR_UNVERIFIED, 3, samples};
}
static GstElement *pipeline(const gchar *description)
{
    GError *error = NULL;
    GstElement *p = gst_parse_launch(description, &error);
    g_assert_no_error(error);
    g_assert_nonnull(p);
    return p;
}
static int receive(const gchar *socket, int ready)
{
    gchar *description = g_strdup_printf(
        "rkrobotunixfdsrc socket-path=%s ! appsink name=rx sync=false enable-last-sample=false",
        socket);
    GstElement *p = pipeline(description);
    g_free(description);
    GstElement *rx = gst_bin_get_by_name(GST_BIN(p), "rx");
    g_assert_cmpint(gst_element_set_state(p, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
    g_assert_cmpint(write(ready, "R", 1), ==, 1);
    for (guint index = 0; index < 4; ++index) {
        GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(rx), 10 * GST_SECOND);
        g_assert_nonnull(sample);
        GstBuffer *buffer = gst_sample_get_buffer(sample);
        gsize base = 0;
        g_assert_cmpuint(gst_buffer_n_memory(buffer), ==, 1);
        g_assert_cmpuint(gst_memory_get_sizes(gst_buffer_peek_memory(buffer, 0), &base, NULL), ==,
                         STORAGE);
        g_assert_cmpuint(base, ==, index % 2 ? 16 : 0);
        RkrobotCameraFrame identity;
        g_assert_true(rkrobot_camera_frame_meta_read(buffer, &identity, NULL));
        g_assert_cmpstr(identity.stream_id, ==, "fixture");
        g_assert_cmpstr(identity.stream_epoch, ==, "epoch-1");
        g_assert_cmpstr(identity.calibration_sha256, ==, index % 2 ? digest : NULL);
        g_assert_cmpstr(identity.config_revision, ==, "revision-1");
        g_assert_cmpuint(identity.frame_id, ==,
                         G_GUINT64_CONSTANT(9007199254740993) + index + (index >= 2));
        g_assert_cmpuint(GST_BUFFER_OFFSET(buffer), ==, identity.frame_id);
        if (index == 2)
            g_assert_true(GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DISCONT));
        g_assert_cmpstr(identity.timestamp_origin, ==, "publication");
        g_assert_cmpstr(identity.clock_id, ==, "monotonic");
        g_assert_cmpuint(identity.timestamp_ns, ==, (guint64)index * GST_SECOND);
        RkrobotSensorFrame expected, actual;
        RkrobotImuSample samples[3];
        payload(index, &expected, samples);
        g_assert_true(rkrobot_sensor_frame_meta_read(buffer, &actual, NULL));
        g_assert_cmpuint(actual.exposure_start_us, ==, expected.exposure_start_us);
        g_assert_cmpuint(actual.exposure_end_us, ==, expected.exposure_end_us);
        g_assert_cmpuint(actual.imu_count, ==, 3);
        g_assert_cmpfloat(actual.acceleration_scale, ==, expected.acceleration_scale);
        g_assert_cmpfloat(actual.angular_velocity_scale, ==, expected.angular_velocity_scale);
        g_assert_cmpint(actual.scale_units, ==, expected.scale_units);
        for (guint i = 0; i < 3; ++i) {
            g_assert_cmpuint(actual.imu[i].device_time_us, ==, samples[i].device_time_us);
            for (guint axis = 0; axis < 3; ++axis) {
                g_assert_cmpint(actual.imu[i].acceleration_raw[axis], ==,
                                samples[i].acceleration_raw[axis]);
                g_assert_cmpint(actual.imu[i].angular_velocity_raw[axis], ==,
                                samples[i].angular_velocity_raw[axis]);
            }
        }
        const GstStructure *caps = gst_caps_get_structure(gst_sample_get_caps(sample), 0);
        gint width = 0, height = 0, views = 0;
        g_assert_true(gst_structure_get_int(caps, "width", &width));
        g_assert_true(gst_structure_get_int(caps, "height", &height));
        g_assert_true(gst_structure_get_int(caps, "views", &views));
        g_assert_cmpint(width, ==, 4);
        g_assert_cmpint(height, ==, 2);
        g_assert_cmpint(views, ==, 2);
        g_assert_cmpstr(gst_structure_get_string(caps, "multiview-mode"), ==, "side-by-side");
        GstVideoMeta *video = gst_buffer_get_video_meta(buffer);
        g_assert_nonnull(video);
        g_assert_cmpuint(video->width, ==, 4);
        g_assert_cmpuint(video->height, ==, 2);
        g_assert_cmpuint(video->n_planes, ==, 2);
        g_assert_cmpuint(video->offset[0], ==, Y_OFFSET);
        g_assert_cmpuint(video->offset[1], ==, UV_OFFSET);
        g_assert_cmpint(video->stride[0], ==, STRIDE);
        g_assert_cmpint(video->stride[1], ==, STRIDE);
        GstMapInfo map = GST_MAP_INFO_INIT;
        g_assert_true(gst_buffer_map(buffer, &map, GST_MAP_READ));
        g_assert_cmpuint(map.size, ==, STORAGE);
        for (gsize i = 0; i < STORAGE; ++i)
            g_assert_cmpuint(map.data[i], ==, index * STORAGE + i);
        gst_buffer_unmap(buffer, &map);
        gst_sample_unref(sample);
        g_assert_cmpint(write(ready, "F", 1), ==, 1);
    }
    close(ready);
    gst_element_set_state(p, GST_STATE_NULL);
    gst_object_unref(rx);
    gst_object_unref(p);
    return 0;
}
int main(int argc, char **argv)
{
    alarm(120);
    gst_init(&argc, &argv);
    g_assert_nonnull(rkrobot_sensor_frame_meta_register());
    g_assert_nonnull(rkrobot_camera_frame_meta_register());
    g_assert_nonnull(gst_video_meta_get_info());
    if (argc == 4 && !strcmp(argv[1], "--receive"))
        return receive(argv[2], atoi(argv[3]));
    GError *error = NULL;
    gchar *dir = g_dir_make_tmp("sensor-ipc-XXXXXX", &error);
    g_assert_no_error(error);
    gchar *socket = g_build_filename(dir, "frames.sock", NULL);
    gboolean example = argc >= 3 && !strcmp(argv[1], "--example");
    g_autofree char *hash = NULL;
    if (example && argc == 4) {
        g_autofree char *data = NULL;
        gsize length;
        g_assert_true(g_file_get_contents(argv[3], &data, &length, NULL));
        hash = g_compute_checksum_for_data(G_CHECKSUM_SHA256, (const guchar *)data, length);
    }
    gboolean project_sink = !(argc == 2 && !strcmp(argv[1], "--upstream"));
    gchar *description = g_strdup_printf("appsrc name=tx format=time is-live=true ! %s name=pub "
                                         "socket-path=%s sync=false async=false",
                                         project_sink ? "rkrobotunixfdsink" : "unixfdsink", socket);
    GstElement *p = pipeline(description);
    g_free(description);
    GstElement *tx = gst_bin_get_by_name(GST_BIN(p), "tx");
    GstCaps *caps = gst_caps_from_string("video/x-raw,format=NV12,width=4,height=2,framerate=30/"
                                         "1,multiview-mode=side-by-side,views=2");
    gst_app_src_set_caps(GST_APP_SRC(tx), caps);
    g_assert_cmpint(gst_element_set_state(p, GST_STATE_PLAYING), !=, GST_STATE_CHANGE_FAILURE);
    if (project_sink) {
        g_autoptr(GstPad) pad = gst_element_get_static_pad(tx, "src");
        g_autoptr(GstQuery) query = gst_query_new_allocation(caps, TRUE);
        g_assert_true(gst_pad_peer_query(pad, query));
        g_assert_true(gst_query_find_allocation_meta(query, GST_VIDEO_META_API_TYPE, NULL));
    }
    gst_caps_unref(caps);
    int ready[2];
    g_assert_cmpint(pipe(ready), ==, 0);
    gchar ready_fd[24];
    g_snprintf(ready_fd, sizeof(ready_fd), "%d", ready[1]);
    pid_t child = fork();
    g_assert_cmpint(child, >=, 0);
    if (!child) {
        close(ready[0]);
        /* Use the test path, not /proc/self/exe (which may name QEMU). */
        if (example)
            execl(argv[2], argv[2], socket, "fd", argv[3], (char *)NULL);
        else
            execl(argv[0], argv[0], "--receive", socket, ready_fd, (char *)NULL);
        _exit(127);
    }
    close(ready[1]);
    gchar marker;
    if (!example)
        g_assert_cmpint(read(ready[0], &marker, 1), ==, 1);
    if (project_sink) {
        GstElement *pub = gst_bin_get_by_name(GST_BIN(p), "pub");
        guint clients = 0;
        for (int i = 0; i < 200 && !clients; ++i) {
            g_object_get(pub, "num-clients", &clients, NULL);
            if (!clients)
                g_usleep(10000);
        }
        gst_object_unref(pub);
        g_assert_cmpuint(clients, ==, 1);
    } else {
        /* The distribution's 1.24 sink has no observable client count. */
        g_usleep(2 * G_USEC_PER_SEC);
    }
    for (guint index = 0; index < 4; ++index) {
        int fd = memfd_create("stereo-fixture", MFD_CLOEXEC);
        g_assert_cmpint(fd, >=, 0);
        gsize base = index % 2 ? 16 : 0;
        g_assert_cmpint(ftruncate(fd, base + STORAGE), ==, 0);
        guint8 bytes[STORAGE];
        for (guint i = 0; i < STORAGE; ++i)
            bytes[i] = index * STORAGE + i;
        g_assert_cmpint(pwrite(fd, bytes, STORAGE, base), ==, STORAGE);
        GstAllocator *allocator = gst_fd_allocator_new();
        GstBuffer *buffer = gst_buffer_new();
        GstMemory *memory =
            gst_fd_allocator_alloc(allocator, fd, base + STORAGE, GST_FD_MEMORY_FLAG_NONE);
        gst_memory_resize(memory, base, STORAGE);
        gst_buffer_append_memory(buffer, memory);
        gst_object_unref(allocator);
        gsize offsets[GST_VIDEO_MAX_PLANES] = {Y_OFFSET, UV_OFFSET};
        gint strides[GST_VIDEO_MAX_PLANES] = {STRIDE, STRIDE};
        g_assert_nonnull(gst_buffer_add_video_meta_full(
            buffer, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_NV12, 4, 2, 2, offsets, strides));
        RkrobotCameraFrame identity = {"fixture",
                                       "epoch-1",
                                       G_GUINT64_CONSTANT(9007199254740993) + index + (index >= 2),
                                       "revision-1",
                                       "publication",
                                       "monotonic",
                                       (guint64)index * GST_SECOND,
                                       example ? hash : (index % 2 ? digest : NULL)};
        GST_BUFFER_OFFSET(buffer) = identity.frame_id;
        if (index == 2)
            GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DISCONT);
        g_assert_true(rkrobot_camera_frame_meta_add(buffer, &identity, NULL));
        RkrobotSensorFrame f;
        RkrobotImuSample samples[3];
        payload(index, &f, samples);
        g_assert_true(rkrobot_sensor_frame_meta_add(buffer, &f, NULL));
        GST_BUFFER_PTS(buffer) = index * GST_SECOND / 30;
        GST_BUFFER_DURATION(buffer) = GST_SECOND / 30;
        g_assert_cmpint(gst_app_src_push_buffer(GST_APP_SRC(tx), buffer), ==, GST_FLOW_OK);
        if (example)
            break;
        /* This fixture checks identity and fidelity, not deliberate pending-queue drops. */
        g_assert_cmpint(read(ready[0], &marker, 1), ==, 1);
        g_assert_cmpint(marker, ==, 'F');
    }
    close(ready[0]);
    int status;
    g_assert_cmpint(waitpid(child, &status, 0), ==, child);
    g_assert_true(WIFEXITED(status));
    g_assert_cmpint(WEXITSTATUS(status), ==, 0);
    gst_element_set_state(p, GST_STATE_NULL);
    gst_object_unref(tx);
    gst_object_unref(p);
    g_assert_cmpint(rmdir(dir), ==, 0);
    g_free(socket);
    g_free(dir);
    if (example) {
        g_print("PASS video-only receiver example\n");
        return 0;
    }
    g_print("PASS unixfd separate-process stereo/IMU raw fidelity: 4 frames, overlap, duplicate, "
            "nonmonotonic\n");
    return 0;
}
