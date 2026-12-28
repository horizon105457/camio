#include "../publication.h"
#include "../uvc.h"
#include <rkrobot/sensor-frame.h>
#include <gst/allocators/gstdmabuf.h>
#include <rkrobot/source-interface.h>
#include <rkrobot/frame-meta.h>
#include <gst/video/video.h>
#include <fcntl.h>

typedef struct {
    GstElement parent;
    guint calls;
    gboolean fail, held;
    guint queries;
} Fixture;
typedef GstElementClass FixtureClass;

static gboolean init_controls(RkrobotCameraSource *source, GVariant *values, GError **error)
{
    Fixture *fixture = (Fixture *)source;
    ++fixture->calls;
    return !fixture->fail;
}
static void controls(RkrobotCameraSourceInterface *iface) { iface->initialize = init_controls; }
G_DEFINE_TYPE_WITH_CODE(Fixture, fixture, GST_TYPE_ELEMENT,
                        G_IMPLEMENT_INTERFACE(RKROBOT_TYPE_CAMERA_SOURCE, controls))
static void get_property(GObject *object, guint id, GValue *value, GParamSpec *spec)
{
    Fixture *fixture = (Fixture *)object;
    ++fixture->queries;
    g_value_set_boolean(value, fixture->held);
}

static void fixture_class_init(FixtureClass *klass)
{
    G_OBJECT_CLASS(klass)->get_property = get_property;
    g_object_class_install_property(
        G_OBJECT_CLASS(klass), 1,
        g_param_spec_boolean("has-outstanding", "Held", "Fake peer", FALSE, G_PARAM_READABLE));
}
static void fixture_init(Fixture *fixture) {}

// Exercise ownership and the allocator type without mapping or importing a real surface.
static void frame(Capture *capture, guint64 offset, guint64 expected, const char *digest,
                  gboolean gap)
{
    g_autoptr(GstAllocator) allocator = gst_dmabuf_allocator_new();
    GstBuffer *buffer = gst_buffer_new();
    gst_buffer_append_memory(
        buffer, gst_dmabuf_allocator_alloc(allocator, open("/dev/null", O_RDONLY), 32));
    const gboolean ready = expected != GST_BUFFER_OFFSET_NONE;
    GST_BUFFER_OFFSET(buffer) = offset;
    GST_BUFFER_PTS(buffer) = 123 * GST_MSECOND;
    GstMemory *storage = gst_buffer_peek_memory(buffer, 0);
    g_autoptr(GstBuffer) other = gst_buffer_ref(buffer);
    GstPadProbeInfo probe = {.type = GST_PAD_PROBE_TYPE_BUFFER, .data = buffer};
    GstPadProbeReturn result = publish(NULL, &probe, capture);
    buffer = GST_PAD_PROBE_INFO_BUFFER(&probe);
    g_assert_cmpint(result, ==, ready ? GST_PAD_PROBE_OK : GST_PAD_PROBE_DROP);
    RkrobotCameraFrame meta;
    g_assert_cmpint(rkrobot_camera_frame_meta_read(buffer, &meta, NULL), ==, ready);
    if (ready) {
        g_assert_cmpstr(meta.calibration_sha256, ==, digest);
        g_assert_cmpuint(meta.frame_id, ==, expected);
        g_assert_cmpuint(GST_BUFFER_OFFSET(buffer), ==, offset);
        g_assert_cmpuint(GST_BUFFER_PTS(buffer), ==, 123 * GST_MSECOND);
        g_assert_cmpint(GST_BUFFER_FLAG_IS_SET(buffer, GST_BUFFER_FLAG_DISCONT), ==, gap);
        g_assert_true(storage == gst_buffer_peek_memory(buffer, 0));
    }
    gst_buffer_unref(buffer);
}

static void mode(Capture *capture, int width)
{
    g_autoptr(GstCaps) caps = gst_caps_new_simple("video/x-raw", "width", G_TYPE_INT, width, NULL);
    g_autoptr(GstEvent) event = gst_event_new_caps(caps);
    GstPadProbeInfo probe = {.type = GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, .data = event};
    bind_mode(NULL, &probe, capture);
}

static void run(gboolean fail)
{
    g_autoptr(GstBus) bus = gst_bus_new();
    g_autoptr(GstElement) source = g_object_new(fixture_get_type(), NULL);
    gst_element_set_bus(source, bus);
    Fixture *fixture = (Fixture *)source;
    fixture->fail = fail;
    g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
    g_autoptr(GVariant) values = g_variant_ref_sink(g_variant_new_parsed("{'gain': <1>}"));
    g_autoptr(GstCaps) caps = gst_caps_from_string("video/x-raw,width=4");
    CamioConfig cfg = {
        .controls = values, .calibration_sha256 = "fixture", .calibration_caps = caps};
    Capture capture = {.loop = loop,
                       .source = source,
                       .sink = source,
                       .config = &cfg,
                       .phase = WAITING,
                       .epoch = "epoch",
                       .instance = "cam",
                       .revision = "revision"};
    mode(&capture, 4);
    frame(&capture, 21, GST_BUFFER_OFFSET_NONE, NULL, FALSE);
    frame(&capture, 22, GST_BUFFER_OFFSET_NONE, NULL, FALSE);
    g_assert_cmpuint(fixture->calls, ==, 0);
    g_autoptr(GstMessage) msg = gst_bus_pop_filtered(bus, GST_MESSAGE_APPLICATION);
    g_assert_nonnull(msg);
    g_assert_false(gst_bus_have_pending(bus));
    message(bus, msg, &capture);
    g_assert_cmpint(capture.status, ==, fail);
    g_assert_cmpuint(fixture->calls, ==, 1);
    frame(&capture, 23, fail ? GST_BUFFER_OFFSET_NONE : 23, "fixture", FALSE);
    g_assert_cmpint(capture.have_offset, ==, !fail);
    if (fail)
        return;
    mode(&capture, 8);
    frame(&capture, 26, 26, NULL, TRUE);
    g_assert_cmpuint(capture.missing, ==, 2);
    check_progress(&capture);
    check_progress(&capture);
    g_assert_cmpuint(fixture->queries, ==, 0);
    fixture->held = TRUE;
    for (int i = 0; i < 12; ++i)
        check_progress(&capture);
    g_assert_true(capture.waiting_returns);
    g_assert_cmpint(capture.status, ==, 0);
    fixture->held = FALSE;
    frame(&capture, 27, 27, NULL, FALSE);
    check_progress(&capture);
    g_assert_false(capture.waiting_returns);
    g_assert_cmpuint(capture.ticks, ==, 0);
    fixture->held = TRUE;
    check_progress(&capture);
    check_progress(&capture);
    fixture->held = FALSE;
    check_progress(&capture);
    for (int i = 0; i < 4; ++i)
        check_progress(&capture);
    g_assert_cmpint(capture.status, ==, 0);
    check_progress(&capture);
    g_assert_cmpint(capture.status, ==, 1);

    capture.have_offset = FALSE;
    capture.missing = 0;
    const guint64 wrap = G_GUINT64_CONSTANT(1) << 32;
    frame(&capture, wrap - 1, wrap - 1, NULL, FALSE);
    frame(&capture, 0, wrap, NULL, FALSE);
    frame(&capture, 2, wrap + 2, NULL, TRUE);
    g_assert_cmpuint(capture.missing, ==, 1);
    const guint64 invalid[] = {2, 1, GST_BUFFER_OFFSET_NONE, 2 + wrap / 2};
    for (guint i = 0; i < G_N_ELEMENTS(invalid); ++i) {
        frame(&capture, invalid[i], GST_BUFFER_OFFSET_NONE, NULL, FALSE);
        g_autoptr(GstMessage) error = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
        g_assert_nonnull(error);
        g_assert_cmpuint(capture.frame_id, ==, wrap + 2);
    }
    capture.have_offset = FALSE;
    frame(&capture, wrap + 18, wrap + 18, NULL, FALSE);
    frame(&capture, wrap + 19, wrap + 19, NULL, FALSE);
}

// Query through the actual v4l2src pad without opening the device.
static gboolean answer(GstPad *pad, GstObject *parent, GstQuery *query)
{
    if (GST_QUERY_TYPE(query) != GST_QUERY_ALLOCATION)
        return gst_pad_query_default(pad, parent, query);
    gboolean supplied;
    gst_query_parse_allocation(query, NULL, &supplied);
    g_assert_cmpuint(gst_query_get_n_allocation_pools(query), ==, 0);
    if (supplied)
        gst_query_add_allocation_pool(query, NULL, 1024, 9, 11);
    return TRUE;
}

static void allocation(void)
{
    g_autoptr(GstElement) src = gst_element_factory_make("v4l2src", NULL);
    g_assert_nonnull(src);
    configure_capture_pool(src);
    g_autoptr(GstPad) pad = gst_element_get_static_pad(src, "src");
    g_autoptr(GstPad) peer = gst_pad_new("peer", GST_PAD_SINK);
    gst_pad_set_query_function(peer, answer);
    g_assert_true(gst_pad_set_active(peer, TRUE));
    g_assert_cmpint(gst_pad_link_full(pad, peer, GST_PAD_LINK_CHECK_NOTHING), ==, GST_PAD_LINK_OK);
    for (int i = 0; i < 3; ++i) {
        g_autoptr(GstCaps) caps =
            gst_caps_from_string(i == 2 ? "image/jpeg" : "video/x-raw,format=NV12");
        g_autoptr(GstQuery) query = gst_query_new_allocation(caps, i == 1);
        g_assert_true(gst_pad_peer_query(pad, query));
        g_assert_cmpuint(gst_query_get_n_allocation_pools(query), ==, i == 2 ? 0 : 1);
        if (i != 2) {
            guint size, min, max;
            gst_query_parse_nth_allocation_pool(query, 0, NULL, &size, &min, &max);
            g_assert_cmpuint(size, ==, i ? 1024 : 0);
            g_assert_cmpuint(min, ==, i ? 9 : 6);
            g_assert_cmpuint(max, ==, i ? 11 : 0);
        }
    }
    gst_pad_unlink(pad, peer);
    gst_pad_set_active(peer, FALSE);
}

static void pipeline_allocation(void)
{
    g_autoptr(GError) error = NULL;
    g_autoptr(GstElement) pipeline = gst_parse_launch(
        "v4l2src name=source io-mode=dmabuf ! capsfilter caps=video/x-raw,format=NV12 ! "
        "rkrobotunixfdsink name=publish sync=false async=false enable-last-sample=false",
        &error);
    g_assert_no_error(error);
    g_autoptr(GstElement) src = gst_bin_get_by_name(GST_BIN(pipeline), "source");
    configure_capture_pool(src);
    g_autoptr(GstPad) pad = gst_element_get_static_pad(src, "src");
    g_autoptr(GstCaps) caps =
        gst_caps_from_string("video/x-raw,format=NV12,width=1280,height=720,framerate=30/1");
    g_autoptr(GstQuery) query = gst_query_new_allocation(caps, TRUE);
    g_assert_true(gst_pad_peer_query(pad, query));
    g_assert_true(gst_query_find_allocation_meta(query, GST_VIDEO_META_API_TYPE, NULL));
    g_assert_cmpuint(gst_query_get_n_allocation_pools(query), ==, 1);
    guint min;
    gst_query_parse_nth_allocation_pool(query, 0, NULL, NULL, &min, NULL);
    g_assert_cmpuint(min, ==, 6);
    g_print("PASS v4l2src through NV12 capsfilter to private sink: VideoMeta, min=6\n");
}

static void jpeg_identity(void)
{
    g_autoptr(GstElement) decoder = gst_element_factory_make("identity", NULL);
    g_autoptr(GstPad) sink = gst_element_get_static_pad(decoder, "sink");
    g_autoptr(GstPad) src = gst_element_get_static_pad(decoder, "src");
    g_autoptr(GstBus) bus = gst_bus_new();
    gst_element_set_bus(decoder, bus);
    for (int i = 0; i < 3; ++i) {
        GstBuffer *input = gst_buffer_new();
        GST_BUFFER_OFFSET(input) = 117;
        GST_BUFFER_PTS(input) = 123456789;
        GstPadProbeInfo probe = {.type = GST_PAD_PROBE_TYPE_BUFFER, .data = input};
        g_assert_cmpint(uvc_identity(sink, &probe, decoder), ==, GST_PAD_PROBE_OK);
        GstBuffer *out = gst_buffer_new();
        if (i != 2)
            g_assert_true(gst_buffer_copy_into(out, input, GST_BUFFER_COPY_META, 0, 0));
        gst_buffer_unref(input);
        GST_BUFFER_OFFSET(out) = 1;
        GST_BUFFER_PTS(out) = i == 1 ? 123456790 : 123456789;
        probe.data = out;
        GstPadProbeReturn result = uvc_identity(src, &probe, decoder);
        if (!i) {
            g_assert_cmpint(result, ==, GST_PAD_PROBE_OK);
            g_assert_cmpuint(GST_BUFFER_OFFSET(out), ==, 117);
            g_assert_cmpuint(GST_BUFFER_PTS(out), ==, 123456789);
            g_assert_null(gst_buffer_get_meta(out, rkrobot_capture_identity_meta_register()->api));
        } else {
            g_assert_cmpint(result, ==, GST_PAD_PROBE_DROP);
            g_autoptr(GstMessage) error = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
            g_assert_nonnull(error);
        }
        gst_buffer_unref(out);
    }
    g_print("PASS MJPEG association: renumbered output, missing identity, PTS mismatch\n");
}

static void uvc_routes(gboolean without_mpp)
{
    g_assert_false(uvc_format_valid("H264"));
    g_assert_true(uvc_format_valid("MJPG"));
    g_assert_true(uvc_format_valid("YUY2"));
    const char *formats[] = {NULL, "YUYV", "MJPEG"};
    const char *factories[] = {NULL, "rkrobotrgascale", "mppjpegdec"};
    for (int i = 0; i < 3; ++i) {
        if (without_mpp && i == 2) {
            g_print("SKIP MJPEG/MPP pipeline (--without-mpp)\n");
            continue;
        }
        g_autoptr(GstElement) pipeline = uvc_pipeline(formats[i], 640, 480, 30);
        g_assert_nonnull(pipeline);
        g_autoptr(GstElement) src = gst_bin_get_by_name(GST_BIN(pipeline), "source");
        g_assert_nonnull(src);
        uvc_bind_decoders(pipeline, src);
        gint io;
        g_object_get(src, "io-mode", &io, NULL);
        GParamSpec *spec = g_object_class_find_property(G_OBJECT_GET_CLASS(src), "io-mode");
        g_assert_cmpstr(g_enum_get_value(G_PARAM_SPEC_ENUM(spec)->enum_class, io)->value_nick, ==,
                        i == 2 ? "mmap" : "dmabuf");
        if (i) {
            g_autoptr(GstIterator) it =
                gst_bin_iterate_all_by_element_factory_name(GST_BIN(pipeline), factories[i]);
            GValue value = G_VALUE_INIT;
            g_assert_cmpint(gst_iterator_next(it, &value), ==, GST_ITERATOR_OK);
            GstElement *filter = g_value_get_object(&value);
            gint mode;
            g_object_get(filter, i == 2 ? "format" : "scale-divisor", &mode, NULL);
            g_assert_cmpint(mode, ==, i == 2 ? GST_VIDEO_FORMAT_NV12 : 1);
            g_value_unset(&value);
        }
        g_print("PASS UVC %s pipeline (NULL state)\n", formats[i] ? formats[i] : "NV12");
    }
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    gboolean without_mpp = argc == 2 && g_str_equal(argv[1], "--without-mpp");
    g_assert_true(argc == 1 || without_mpp);
    uvc_routes(without_mpp);
    jpeg_identity();
    allocation();
    pipeline_allocation();
    run(FALSE);
    run(TRUE);
    g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
    Capture capture = {.loop = loop};
    for (int i = 0; i < 4; ++i)
        check_progress(&capture);
    g_assert_cmpint(capture.status, ==, 1);
    g_print("PASS raw allocation, offset continuity, startup controls, mode change, lease wait and "
            "timeout\n");
}
