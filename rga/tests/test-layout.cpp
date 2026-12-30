// SPDX-License-Identifier: GPL-3.0-or-later
#include "../plugin.cpp"
#include <gst/allocators/allocators.h>
#include <sys/mman.h>
#include <cstddef>

// ARM64 offsets and commands from the 1.3.13 kernel interface.
static_assert(RGA_BLIT_SYNC == 0x5017U);
static_assert(RGA_IOC_GET_DRVIER_VERSION == 0x801c7201U);
static_assert(RGA_IOC_IMPORT_BUFFER == 0xc0107203U);
static_assert(RGA_IOC_RELEASE_BUFFER == 0x40107204U);
static_assert(sizeof(rga_buffer_pool) == 16 && offsetof(rga_buffer_pool, size) == 8);
static_assert(offsetof(rga_external_buffer, handle) == 12);
static_assert(offsetof(rga_external_buffer, memory_info) + offsetof(rga_memory_parm, size) == 28);
static_assert(offsetof(rga_req, scale_mode) == 210 && offsetof(rga_req, core) == 352);
static_assert(offsetof(rga_req, handle_flag) == 360);

// Synthetic FD layouts, never hardware execution.
static GstBuffer *buffer(unsigned w, unsigned h, bool split, unsigned stride = 0, unsigned rows = 0,
                         unsigned x = 0)
{
    auto *result = gst_buffer_new();
    auto *allocator = gst_dmabuf_allocator_new();
    if (!stride)
        stride = w;
    if (!rows)
        rows = h;
    const gsize bytes = gsize(stride) * rows;
    for (unsigned i = 0; i < (split ? 2u : 1u); ++i) {
        const gsize size = split ? (i ? bytes / 2 : bytes) : bytes * 3 / 2;
        int fd = memfd_create("layout-fixture-not-real-dma", MFD_CLOEXEC);
        g_assert_cmpint(fd, >=, 0);
        g_assert_cmpint(ftruncate(fd, size), ==, 0);
        gst_buffer_append_memory(result, gst_dmabuf_allocator_alloc(allocator, fd, size));
    }
    gst_object_unref(allocator);
    gsize offsets[GST_VIDEO_MAX_PLANES] = {x, bytes + x};
    gint strides[GST_VIDEO_MAX_PLANES] = {gint(stride), gint(stride)};
    gst_buffer_add_video_meta_full(result, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_NV12, w, h,
                                   2, offsets, strides);
    return result;
}
static GstCaps *caps(unsigned w, unsigned h, bool stereo)
{
    auto *c = gst_caps_new_simple("video/x-raw", "format", G_TYPE_STRING, "NV12", "width",
                                  G_TYPE_INT, w, "height", G_TYPE_INT, h, "interlace-mode",
                                  G_TYPE_STRING, "progressive", nullptr);
    if (stereo)
        gst_caps_set_simple(c, "multiview-mode", G_TYPE_STRING, "side-by-side", "views", G_TYPE_INT,
                            2, nullptr);
    return c;
}
static void dimensions(GstCaps *c, unsigned w, unsigned h)
{
    int width = 0, height = 0;
    g_assert_true(gst_structure_get_int(gst_caps_get_structure(c, 0), "width", &width));
    g_assert_true(gst_structure_get_int(gst_caps_get_structure(c, 0), "height", &height));
    g_assert_cmpuint(width, ==, w);
    g_assert_cmpuint(height, ==, h);
}
// Stand in for DMA_HEAP_IOCTL_ALLOC only. Exercise the production pool config,
// blocking limits, metadata and lifetime without accessing an accelerator.
static GstMemory *fixture_alloc(GstAllocator *allocator, gsize size, GstAllocationParams *)
{
    int fd = memfd_create("test-surface", MFD_CLOEXEC);
    g_assert_cmpint(fd, >=, 0);
    g_assert_cmpint(ftruncate(fd, size), ==, 0);
    return gst_dmabuf_allocator_alloc(allocator, fd, size);
}

static void packed_capture(GstBaseTransform *element)
{
    auto *self = reinterpret_cast<RkRobotScale *>(element);
    g_object_set(element, "view", "main", "scale-divisor", 1u, nullptr);
    g_autoptr(GstCaps) input = caps(640, 480, false);
    gst_caps_set_simple(input, "format", G_TYPE_STRING, "YUY2", nullptr);
    g_autoptr(GstCaps) output = transform_caps(element, GST_PAD_SINK, input, nullptr);
    dimensions(output, 640, 480);
    g_assert_true(set_caps(element, input, output));
    g_autoptr(GstCaps) reverse = transform_caps(element, GST_PAD_SRC, output, nullptr);
    g_assert_true(gst_caps_can_intersect(reverse, input));
    g_autoptr(GstQuery) upstream = gst_query_new_allocation(input, TRUE);
    g_assert_true(propose_allocation(element, nullptr, upstream));
    guint requested;
    gst_query_parse_nth_allocation_pool(upstream, 0, nullptr, nullptr, &requested, nullptr);
    g_assert_cmpuint(requested, ==, 2);
    g_assert_true(gst_query_find_allocation_meta(upstream, GST_VIDEO_META_API_TYPE, nullptr));
    g_autoptr(GstQuery) query = gst_query_new_allocation(output, TRUE);
    gst_shm_allocator_init_once();
    g_autoptr(GstAllocator) shm = gst_shm_allocator_get();
    gst_query_add_allocation_param(query, shm, nullptr);
    g_assert_true(decide_allocation(element, query));
    g_autoptr(GstBufferPool) pool = nullptr;
    guint size, low, high;
    gst_query_parse_nth_allocation_pool(query, 0, &pool, &size, &low, &high);
    g_assert_true(GST_IS_VIDEO_BUFFER_POOL(pool));
    g_assert_cmpuint(size, ==, 640 * 480 * 3 / 2);
    g_assert_cmpuint(low, ==, 6);
    g_assert_cmpuint(high, ==, 6);
    auto *config = gst_buffer_pool_get_config(pool);
    GstAllocator *allocator = nullptr;
    g_assert_true(gst_buffer_pool_config_get_allocator(config, &allocator, nullptr));
    g_assert_true(G_TYPE_CHECK_INSTANCE_TYPE(allocator, camio_heap_get_type()));
    auto *klass = GST_ALLOCATOR_GET_CLASS(allocator);
    g_assert_true(klass->alloc == heap_alloc);
    klass->alloc = fixture_alloc;
    gst_structure_free(config);
    g_assert_true(gst_buffer_pool_set_active(pool, TRUE));
    klass->alloc = heap_alloc;
    GstBufferPoolAcquireParams params{};
    params.flags = GST_BUFFER_POOL_ACQUIRE_FLAG_DONTWAIT;
    GstBuffer *buffers[6]{}, *extra = nullptr;
    for (auto &b : buffers)
        g_assert_cmpint(gst_buffer_pool_acquire_buffer(pool, &b, &params), ==, GST_FLOW_OK);
    g_assert_cmpint(gst_buffer_pool_acquire_buffer(pool, &extra, &params), ==, GST_FLOW_EOS);
    g_autoptr(GstBuffer) in = gst_buffer_new();
    gst_buffer_append_memory(in, fixture_alloc(allocator, 1344 * 480, nullptr));
    gsize offsets[GST_VIDEO_MAX_PLANES]{};
    gint strides[GST_VIDEO_MAX_PLANES] = {1344};
    auto *meta = gst_buffer_add_video_meta_full(
        in, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_YUY2, 640, 480, 1, offsets, strides);
    g_assert_nonnull(meta);
    ScaleLayout layout{};
    auto valid = [&]() {
        return scale_layout(in, buffers[0], self->input, self->geometry, layout);
    };
    g_assert_true(valid());
    auto job = scale_request(layout, 0, 17, 0, 18);
    g_assert_cmpuint(job.core, ==, 0);
    g_assert_cmpuint(job.src.format, ==, 0x1c);
    g_assert_cmpuint(job.src.vir_w, ==, 672);
    g_assert_cmpuint(job.src.uv_addr, ==, 0);
    g_assert_cmpuint(job.dst.format, ==, 0x0a);
    g_assert_cmpuint(job.dst.vir_w, ==, 640);
    GST_BUFFER_OFFSET(in) = 321;
    GST_BUFFER_PTS(in) = GST_SECOND;
    g_assert_true(GST_BASE_TRANSFORM_GET_CLASS(element)->copy_metadata(element, in, buffers[0]));
    g_assert_cmpuint(GST_BUFFER_OFFSET(buffers[0]), ==, 321);
    g_assert_cmpuint(GST_BUFFER_PTS(buffers[0]), ==, GST_SECOND);
    g_assert_cmpint(gst_buffer_get_video_meta(buffers[0])->format, ==, GST_VIDEO_FORMAT_NV12);
    meta->stride[0] = 640;
    g_assert_false(valid());
    meta->stride[0] = 1344;
    meta->offset[0] = 2;
    g_assert_false(valid());
    meta->offset[0] = 0;
    meta->format = GST_VIDEO_FORMAT_UYVY;
    g_assert_false(valid());
    meta->format = GST_VIDEO_FORMAT_YUY2;
    gst_buffer_resize(in, 0, 1344 * 479);
    g_assert_false(valid());
    gst_buffer_unref(buffers[0]);
    g_assert_cmpint(gst_buffer_pool_acquire_buffer(pool, &buffers[0], &params), ==, GST_FLOW_OK);
    for (auto *b : buffers)
        gst_buffer_unref(b);
    g_assert_true(gst_buffer_pool_set_active(pool, FALSE));
    g_object_set(element, "view", "stereo", "scale-divisor", 2u, nullptr);
    g_assert_false(set_caps(element, input, output));
    g_object_set(element, "view", "main", nullptr);
    g_print("PASS YUY2 padded stride, NV12 request, capture timing and six-slot pool reuse\n");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    auto *element = GST_BASE_TRANSFORM(g_object_new(rk_robot_scale_get_type(), nullptr));
    auto *self = reinterpret_cast<RkRobotScale *>(element);
    packed_capture(element);
    for (const auto &size : {std::make_pair(4224, 3136), std::make_pair(1920, 1080)}) {
        auto *in_caps = caps(size.first, size.second, false);
        auto *out_caps = transform_caps(element, GST_PAD_SINK, in_caps, nullptr);
        g_assert_true(set_caps(element, in_caps, out_caps));
        auto *in = buffer(size.first, size.second, true);
        auto *out = buffer(size.first / 2, size.second / 2, false);
        ScaleLayout layout{};
        g_assert_true(scale_layout(in, out, self->input, self->geometry, layout));
        g_assert_true(layout.split);
        const auto split_job = scale_request(layout, 0, 17, 18, 19);
        g_assert_cmpuint(split_job.core, ==, 0);
        g_assert_cmpuint(split_job.src.uv_addr, ==, 18);
        g_assert_cmpuint(split_job.scale_mode, ==, 0x33);
        g_assert_cmpuint(split_job.src.format, ==, 0x0a);
        g_assert_cmpuint(layout.regions[0].width, ==, guint(size.first));
        gst_buffer_get_video_meta(out)->offset[1]++;
        g_assert_false(scale_layout(in, out, self->input, self->geometry, layout));
        gst_buffer_get_video_meta(out)->offset[1]--;
        gst_buffer_get_video_meta(in)->stride[1]++;
        g_assert_false(scale_layout(in, out, self->input, self->geometry, layout));
        gst_buffer_unref(in);
        gst_buffer_unref(out);
        in = buffer(size.first, size.second, true, size.first, size.second + 16);
        out = buffer(size.first / 2, size.second / 2, false, size.first / 2, size.second / 2 + 4);
        g_assert_true(scale_layout(in, out, self->input, self->geometry, layout));
        g_assert_cmpuint(layout.input_rows, ==, guint(size.second + 16));
        g_assert_cmpuint(layout.output_rows, ==, guint(size.second / 2 + 4));
        gst_buffer_unref(in);
        gst_buffer_unref(out);
        gst_caps_unref(in_caps);
        gst_caps_unref(out_caps);
    }
    auto *stereo_caps = caps(3840, 1200, true);
    for (const char *view : {"left", "right", "stereo"}) {
        g_object_set(element, "view", view, "scale-divisor", 2u, nullptr);
        auto *out_caps = transform_caps(element, GST_PAD_SINK, stereo_caps, nullptr);
        const bool both = !strcmp(view, "stereo");
        g_assert_cmpstr(
            gst_structure_get_string(gst_caps_get_structure(out_caps, 0), "multiview-mode"), ==,
            both ? "side-by-side" : view);
        dimensions(out_caps, both ? 1920 : 960, 600);
        auto *reverse = transform_caps(element, GST_PAD_SRC, out_caps, nullptr);
        dimensions(reverse, 3840, 1200);
        g_assert_true(set_caps(element, stereo_caps, out_caps));
        auto *in = buffer(3840, 1200, false, 4000, 1200, 160);
        auto *out = buffer(both ? 1920 : 960, 600, false, both ? 1920 : 960, 608);
        ScaleLayout l{};
        g_assert_true(scale_layout(in, out, self->input, self->geometry, l));
        g_assert_false(l.split);
        g_assert_cmpuint(l.count, ==, both ? 2 : 1);
        g_assert_cmpuint(l.regions[0].source_x, ==, !strcmp(view, "right") ? 2080 : 160);
        g_assert_cmpuint(l.regions[0].width, ==, 1920);
        auto request = scale_request(l, 0, 11, 0, 22);
        g_assert_cmpuint(request.core, ==, 0);
        g_assert_cmpuint(request.src.uv_addr, ==, 0);
        g_assert_cmpuint(request.src.vir_w, ==, 4000);
        g_assert_cmpuint(request.dst.vir_h, ==, 608);
        g_assert_cmpuint(request.dst.act_w, ==, 960);
        if (both) {
            auto right = scale_request(l, 1, 11, 0, 22);
            g_assert_cmpuint(right.src.x_offset, ==, 2080);
            g_assert_cmpuint(right.dst.x_offset, ==, 960);
        }
        auto *shared = gst_memory_share(gst_buffer_peek_memory(in, 0), 160, -1);
        g_assert_nonnull(shared);
        gst_buffer_remove_all_memory(in);
        gst_buffer_append_memory(in, shared);
        gst_buffer_get_video_meta(in)->offset[0] = 0;
        gst_buffer_get_video_meta(in)->offset[1] -= 160;
        g_assert_true(scale_layout(in, out, self->input, self->geometry, l));
        g_assert_cmpuint(l.regions[0].source_x, ==, !strcmp(view, "right") ? 2080 : 160);
        gst_buffer_get_video_meta(in)->offset[1]++;
        g_assert_false(scale_layout(in, out, self->input, self->geometry, l));
        gst_buffer_unref(in);
        gst_buffer_unref(out);
        gst_caps_unref(out_caps);
        gst_caps_unref(reverse);
    }
    for (unsigned divisor : {1u, 2u, 4u}) {
        g_object_set(element, "view", "stereo", "scale-divisor", divisor, nullptr);
        auto *out = transform_caps(element, GST_PAD_SINK, stereo_caps, nullptr);
        dimensions(out, 3840 / divisor, 1200 / divisor);
        g_assert_true(set_caps(element, stereo_caps, out));
        gst_caps_unref(out);
    }
    g_object_set(element, "view", "main", nullptr);
    auto *bad = transform_caps(element, GST_PAD_SINK, stereo_caps, nullptr);
    g_assert_true(gst_caps_is_empty(bad));
    gst_caps_unref(bad);
    g_object_set(element, "view", "stereo", "scale-divisor", 3u, nullptr);
    bad = transform_caps(element, GST_PAD_SINK, stereo_caps, nullptr);
    g_assert_true(gst_caps_is_empty(bad));
    gst_caps_unref(bad);
    g_object_set(element, "view", "left", "scale-divisor", 2u, nullptr);
    auto *mono = caps(1920, 1080, false);
    auto *invalid = transform_caps(element, GST_PAD_SINK, mono, nullptr);
    g_assert_true(gst_caps_is_empty(invalid));
    gst_caps_unref(invalid);
    gst_caps_unref(mono);
    gst_caps_unref(stereo_caps);
    Geometry invalid_geometry{};
    g_assert_false(geometry(3840, 1200, ImageView::Stereo, 16, invalid_geometry));
    g_assert_false(geometry(3842, 1200, ImageView::Stereo, 2, invalid_geometry));
    g_assert_false(geometry(3840, 1202, ImageView::Stereo, 2, invalid_geometry));
    auto *source = buffer(3840, 1200, false);
    auto *derived = buffer(1920, 600, false);
    RkrobotCameraFrame identity{"vio",         "epoch",     17,  "rev",
                                "publication", "monotonic", 123, nullptr};
    RkrobotImuSample sample{101, {-2, 3, 4}, {5, -6, 7}};
    RkrobotSensorFrame sensor{100, 102,    1.0, 2.0, RKROBOT_SENSOR_SCALE_VENDOR_UNVERIFIED,
                              1,   &sample};
    g_assert_true(rkrobot_camera_frame_meta_add(source, &identity, nullptr));
    g_assert_true(rkrobot_sensor_frame_meta_add(source, &sensor, nullptr));
    g_assert_true(GST_BASE_TRANSFORM_GET_CLASS(element)->copy_metadata(element, source, derived));
    gst_buffer_unref(source);
    RkrobotSensorFrame actual{};
    RkrobotCameraFrame frame{};
    g_assert_true(rkrobot_sensor_frame_meta_read(derived, &actual, nullptr));
    g_assert_true(rkrobot_camera_frame_meta_read(derived, &frame, nullptr));
    g_assert_cmpuint(frame.frame_id, ==, 17);
    g_assert_cmpstr(frame.stream_epoch, ==, "epoch");
    g_assert_cmpuint(actual.exposure_start_us, ==, 100);
    g_assert_cmpuint(actual.exposure_end_us, ==, 102);
    g_assert_cmpuint(actual.imu_count, ==, 1);
    g_assert_cmpmem(actual.imu, sizeof(sample), &sample, sizeof(sample));
    g_assert_cmpuint(gst_buffer_get_video_meta(derived)->width, ==, 1920);
    g_assert_null(gst_buffer_get_parent_buffer_meta(derived));
    gst_buffer_unref(derived);
    g_assert_true(stop(element));
    g_assert_true(stop(element));
    gst_object_unref(element);
    return 0;
}
