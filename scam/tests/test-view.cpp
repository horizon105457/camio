// Exercise the actual GstBaseTransform chain, not a manual sequence of vfuncs.
#include "../plugin.cpp"
#include <gst/check/gstharness.h>
#include <sys/mman.h>
#include <algorithm>
#include <array>

static void be32(guint8 *p, guint32 value)
{
    p[0] = value >> 24;
    p[1] = value >> 16;
    p[2] = value >> 8;
    p[3] = value;
}
static void released(gpointer flag, GstMiniObject *) { *static_cast<bool *>(flag) = true; }
constexpr gsize decoded_bytes = 4000 * 1200 * 3 / 2;
constexpr gsize view_bytes = decoded_bytes + 160;
static GstBuffer *input(guint index, bool *freed, gsize visible, gsize capacity)
{
    int fd = memfd_create("scam-view-fixture-not-real-dma", MFD_CLOEXEC);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(ftruncate(fd, capacity), ==, 0);
    auto *allocator = gst_dmabuf_allocator_new();
    auto *buffer = gst_buffer_new();
    auto *pixels = gst_dmabuf_allocator_alloc(allocator, fd, capacity);
    gst_memory_resize(pixels, 0, visible);
    gst_buffer_append_memory(buffer, pixels);
    gst_object_unref(allocator);
    GstMapInfo map = GST_MAP_INFO_INIT;
    g_assert_true(gst_buffer_map(buffer, &map, GST_MAP_WRITE));
    std::memset(map.data, 0, map.size);
    std::array<guint8, 192> wire{};
    wire[0] = 0x10;
    wire[1] = 0x1b;
    const guint32 start = 100000 + 33330 * index;
    be32(wire.data() + 8, start);
    be32(wire.data() + 12, start + 10000);
    for (guint i = 0; i < 11; ++i) {
        be32(wire.data() + 16 + 16 * i, start - 1000 + 3333 * i);
        for (guint j = 0; j < 6; ++j)
            wire[21 + 16 * i + 2 * j] = j + 1;
    }
    for (guint row = 0; row < 96; ++row) {
        auto *p = map.data + (row * 8 + 4) * 4000;
        std::fill(p, p + 160, 255);
        p[4] = p[5] = 0;
        const guint16 bits = wire[2 * row] | (wire[2 * row + 1] << 8);
        for (guint bit = 0; bit < 16; ++bit)
            p[8 + 8 * bit] = p[9 + 8 * bit] = (bits & (1u << bit)) ? 50 : 0;
    }
    map.data[160] = 73;
    map.data[2080] = 149; // left and right image origins
    gst_buffer_unmap(buffer, &map);
    gsize offsets[GST_VIDEO_MAX_PLANES] = {0, 4000 * 1200, 0, 0};
    gint strides[GST_VIDEO_MAX_PLANES] = {4000, 4000, 0, 0};
    g_assert_nonnull(gst_buffer_add_video_meta_full(
        buffer, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_NV12, 4000, 1200, 2, offsets, strides));
    GST_BUFFER_PTS(buffer) = GST_SECOND + index * 33333333ULL;
    GST_BUFFER_DTS(buffer) = GST_BUFFER_PTS(buffer) - 1000;
    GST_BUFFER_DURATION(buffer) = 33333333;
    GST_BUFFER_OFFSET(buffer) = index + 100;
    GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_MARKER);
    RkrobotCaptureIdentity identity{GST_BUFFER_OFFSET(buffer), GST_BUFFER_PTS(buffer),
                                    GST_BUFFER_DURATION(buffer)};
    g_assert_true(rkrobot_capture_identity_meta_add(buffer, &identity, nullptr));
    // A decoder may renumber its output. The view must restore capture identity.
    GST_BUFFER_OFFSET(buffer) = index;
    gst_mini_object_weak_ref(GST_MINI_OBJECT(buffer), released, freed);
    return buffer;
}
static GstHarness *view_harness()
{
    auto *view = GST_ELEMENT(g_object_new(scam_view_get_type(), nullptr));
    auto *h = gst_harness_new_with_element(view, "sink", "src");
    gst_harness_set_src_caps_str(h,
                                 "video/x-raw,format=NV12,width=4000,height=1200,framerate=30/1");
    gst_harness_play(h);
    return h;
}
static void check_view(gsize visible, gsize capacity)
{
    auto *h = view_harness();
    bool freed[3] = {false, false, false};
    for (guint i = 0; i < 3; ++i) {
        g_assert_cmpint(gst_harness_push(h, input(i, &freed[i], visible, capacity)), ==,
                        GST_FLOW_OK);
        g_assert_cmpuint(gst_harness_buffers_in_queue(h), ==, i == 2 ? 1 : 0);
        if (i < 2)
            g_assert_true(freed[i]);
    }
    auto *out = gst_harness_pull(h);
    g_assert_nonnull(out);
    g_assert_cmpuint(GST_BUFFER_PTS(out), ==, GST_SECOND + 2 * 33333333ULL);
    g_assert_cmpuint(GST_BUFFER_DTS(out), ==, GST_SECOND + 2 * 33333333ULL - 1000);
    g_assert_cmpuint(GST_BUFFER_DURATION(out), ==, 33333333);
    g_assert_cmpuint(GST_BUFFER_OFFSET(out), ==, 102);
    g_assert_true(GST_BUFFER_FLAG_IS_SET(out, GST_BUFFER_FLAG_MARKER));
    auto *meta = gst_buffer_get_video_meta(out);
    g_assert_nonnull(meta);
    g_assert_cmpuint(meta->width, ==, 3840);
    g_assert_cmpuint(meta->height, ==, 1200);
    g_assert_cmpuint(meta->offset[0], ==, 160);
    g_assert_cmpuint(meta->offset[1], ==, 4000 * 1200 + 160);
    g_assert_cmpint(meta->stride[0], ==, 4000);
    g_assert_cmpint(meta->stride[1], ==, 4000);
    g_assert_cmpuint(gst_buffer_n_memory(out), ==, 1);
    auto *pixels = gst_buffer_peek_memory(out, 0);
    auto *parent = gst_buffer_get_parent_buffer_meta(out);
    g_assert_nonnull(parent);
    g_assert_cmpuint(gst_buffer_get_size(parent->buffer), ==, visible);
    g_assert_cmpuint(gst_buffer_get_size(out), ==, std::max(visible, view_bytes));
    g_assert_cmpint(gst_dmabuf_memory_get_fd(pixels), ==,
                    gst_dmabuf_memory_get_fd(gst_buffer_peek_memory(parent->buffer, 0)));
    // Rebuild exactly the transported memory range before the distro's native
    // deserializer checks both full-stride plane extents.
    auto *receiver = gst_buffer_new();
    gst_buffer_append_memory(receiver, gst_memory_ref(pixels));
    auto *wire = g_byte_array_new();
    g_assert_true(gst_meta_serialize_simple(&meta->meta, wire));
    guint32 consumed = 0;
    g_assert_nonnull(gst_meta_deserialize(receiver, wire->data, wire->len, &consumed));
    g_assert_cmpuint(consumed, ==, wire->len);
    g_assert_cmpuint(gst_buffer_get_video_meta(receiver)->offset[1], ==, meta->offset[1]);
    g_byte_array_unref(wire);
    gst_buffer_unref(receiver);
    RkrobotSensorFrame sensor{};
    g_assert_true(rkrobot_sensor_frame_meta_read(out, &sensor, nullptr));
    g_assert_cmpuint(sensor.imu_count, ==, 11);
    g_assert_cmpuint(sensor.exposure_start_us, ==, 166660);
    g_assert_cmpuint(sensor.imu[0].device_time_us, ==, 165660);
    g_assert_cmpint(sensor.imu[0].acceleration_raw[0], ==, 1);
    g_assert_cmpint(sensor.imu[10].angular_velocity_raw[2], ==, 6);
    g_assert_false(freed[2]);
    // The frame-group wrapper must retain the decoder parent even after the
    // streaming element has stopped; holding only its DMA-BUF is insufficient.
    gst_harness_teardown(h);
    g_assert_false(freed[2]);
    GstMapInfo map = GST_MAP_INFO_INIT;
    g_assert_true(gst_buffer_map(out, &map, GST_MAP_READ));
    g_assert_cmpuint(map.data[meta->offset[0]], ==, 73);
    g_assert_cmpuint(map.data[meta->offset[0] + 1920], ==, 149);
    gst_buffer_unmap(out, &map);
    g_assert_cmpuint(sensor.imu[0].device_time_us, ==, 165660);
    gst_buffer_unref(out);
    g_assert_true(freed[2]);
}
static void check_selector()
{
    // Real character-device paths with a synthetic qualification probe (no camera required).
    auto probe = [](const char *path, dev_t &id, std::string &) {
        struct stat st {
        };
        if (stat(path, &st) || !S_ISCHR(st.st_mode))
            return false;
        id = st.st_rdev;
        return true;
    };
    std::string selected;
    dev_t id{};
    g_assert_true(select_device("/dev/nul[l]", probe, selected, id).empty());
    g_assert_cmpstr(selected.c_str(), ==, "/dev/null");
    selected.clear();
    g_assert_false(select_device("/dev/rkrobot-nonexistent-camera*", probe, selected, id).empty());
    selected.clear();
    g_assert_true(select_device("/dev/[nz]*", probe, selected, id).find("Multiple qualified") == 0);
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    check_selector();
    check_view(decoded_bytes, view_bytes + 64);   // MPP truncates a larger allocation
    check_view(view_bytes + 64, view_bytes + 64); // original logical size suffices
    auto *h = view_harness();
    bool freed = false;
    g_assert_cmpint(gst_harness_push(h, input(0, &freed, decoded_bytes, view_bytes - 1)), ==,
                    GST_FLOW_ERROR);
    g_assert_cmpuint(gst_harness_buffers_in_queue(h), ==, 0);
    gst_harness_teardown(h);
    g_assert_true(freed);
    return 0;
}
