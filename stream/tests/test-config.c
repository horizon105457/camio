#include "../config.h"
#include <stdio.h>
#include <gst/app/gstappsrc.h>
#include <gst/app/gstappsink.h>

static void selection(void)
{
    g_autoptr(GstElement) pipeline =
        gst_parse_launch("appsrc name=src format=time ! appsink name=rx sync=false", NULL);
    g_autoptr(GstElement) src = gst_bin_get_by_name(GST_BIN(pipeline), "src");
    g_autoptr(GstElement) sink = gst_bin_get_by_name(GST_BIN(pipeline), "rx");
    g_autoptr(GstCaps) caps =
        gst_caps_from_string("video/x-raw,format=NV12,width=16,height=16,framerate=30/1");
    gst_app_src_set_caps(GST_APP_SRC(src), caps);
    camio_select_frames(src, 2);
    g_assert_cmpint(gst_element_set_state(pipeline, GST_STATE_PLAYING), !=,
                    GST_STATE_CHANGE_FAILURE);
    for (int i = 0; i < 6; ++i) {
        GstBuffer *buffer = gst_buffer_new_allocate(NULL, 384, NULL);
        GST_BUFFER_OFFSET(buffer) = i;
        GST_BUFFER_PTS(buffer) = i * GST_SECOND / 30;
        g_assert_cmpint(gst_app_src_push_buffer(GST_APP_SRC(src), buffer), ==, GST_FLOW_OK);
    }
    gst_app_src_end_of_stream(GST_APP_SRC(src));
    for (int i = 0; i < 3; ++i) {
        g_autoptr(GstSample) sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), GST_SECOND);
        g_assert_nonnull(sample);
        int n, d;
        g_assert_true(gst_structure_get_fraction(
            gst_caps_get_structure(gst_sample_get_caps(sample), 0), "framerate", &n, &d));
        g_assert_cmpint(n, ==, 15);
        g_assert_cmpint(d, ==, 1);
        g_assert_cmpuint(GST_BUFFER_OFFSET(gst_sample_get_buffer(sample)), ==, 2 * i);
    }
    g_assert_null(gst_app_sink_try_pull_sample(GST_APP_SINK(sink), GST_SECOND));
    g_assert_true(gst_app_sink_is_eos(GST_APP_SINK(sink)));
    gst_element_set_state(pipeline, GST_STATE_NULL);
}

static void uvc_examples(void)
{
    g_autofree char *data = NULL;
    g_assert_true(g_file_get_contents("stream/uvc.yaml", &data, NULL, NULL));
    g_autoptr(GString) enabled = g_string_new(data);
    g_assert_cmpuint(g_string_replace(enabled, "enabled: false", "enabled: true", 0), ==, 2);
    FILE *fixture = tmpfile();
    g_assert_nonnull(fixture);
    g_assert_cmpuint(fwrite(enabled->str, 1, enabled->len, fixture), ==, enabled->len);
    g_assert_cmpint(fflush(fixture), ==, 0);
    g_autofree char *path = g_strdup_printf("/proc/self/fd/%d", fileno(fixture));
    const char *names[] = {"usb-mjpeg", "usb-yuyv"};
    for (guint i = 0; i < G_N_ELEMENTS(names); ++i) {
        g_auto(CamioConfig) cfg = {0};
        g_assert_true(camio_load(path, names[i], FALSE, &cfg));
        g_autoptr(GstIterator) it = gst_bin_iterate_all_by_element_factory_name(
            GST_BIN(cfg.pipeline), i ? "rkrobotrgascale" : "mppjpegdec");
        GValue elem = G_VALUE_INIT;
        g_assert_cmpint(gst_iterator_next(it, &elem), ==, GST_ITERATOR_OK);
        g_value_unset(&elem);
    }
    fclose(fixture);
    g_print("PASS opt-in UVC YAML examples (NULL state)\n");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    const char *file = "stream/tests/pipelines.yaml";
    g_auto(CamioConfig) raw = {0}, ctrl = {0}, preview = {0};
    g_assert_true(camio_load(file, "raw", FALSE, &raw));
    g_autoptr(GstElement) filter = gst_bin_get_by_name(GST_BIN(raw.pipeline), "filter");
    g_autoptr(GstElement) sink = gst_bin_get_by_name(GST_BIN(raw.pipeline), "publish");
    g_assert_nonnull(filter);
    g_assert_nonnull(sink);
    guint limit;
    g_object_get(sink, "max-inflight", &limit, NULL);
    g_assert_cmpuint(limit, ==, 5);
    g_assert_cmpstr(raw.socket, ==, "/run/camio/raw/video.sock");
    g_assert_true(camio_load(file, "ctrl", FALSE, &ctrl));
    double exposure;
    g_assert_true(g_variant_lookup(ctrl.controls, "exposure_time_us", "d", &exposure));
    g_assert_cmpfloat(exposure, ==, 10000);
    g_assert_true(camio_load(file, "raw", TRUE, &preview));
    g_assert_cmpstr(preview.socket, ==, raw.socket);
    g_assert_cmpstr(preview.address, ==, "127.0.0.1");
    g_assert_cmpstr(preview.port, ==, "8556");
    g_assert_cmpuint(preview.every, ==, 2);
    const char *bad[] = {"bad", "disabled", "missing", "../raw", "bad_limit", "bad_stream"};
    for (guint i = 0; i < G_N_ELEMENTS(bad); ++i) {
        g_auto(CamioConfig) cfg = {0};
        g_assert_false(camio_load(file, bad[i], !g_strcmp0(bad[i], "bad_stream"), &cfg));
    }
    if (argc == 2) {
        g_auto(CamioConfig) calibrated = {0}, mismatch = {0};
        g_assert_true(camio_load(argv[1], "vio", FALSE, &calibrated));
        g_assert_nonnull(calibrated.calibration_caps);
        g_assert_cmpuint(strlen(calibrated.calibration_sha256), ==, 64);
        g_assert_true(camio_load(argv[1], "wrong", FALSE, &mismatch));
        g_assert_null(mismatch.calibration_sha256);
    }
    uvc_examples();
    selection();
    g_print("PASS CamIO YAML: processing, limits, controls, RTSP, selection and rejection\n");
    const char *ids[] = {"front", "vio"};
    for (guint i = 0; i < G_N_ELEMENTS(ids); ++i) {
        g_auto(CamioConfig) pub = {0}, stream = {0};
        g_assert_true(camio_load("stream/cm5.yaml", ids[i], FALSE, &pub));
        gboolean ready = camio_load("stream/cm5.yaml", ids[i], TRUE, &stream);
        g_assert_cmpstr(pub.socket, ==, stream.socket);
        g_assert_nonnull(stream.launch);
        g_autoptr(GstElementFactory) codec = gst_element_factory_find("mpph264enc");
        if (codec) {
            g_assert_true(ready);
            g_print("PASS CM5 %s hardware preview assembled (NULL state)\n", ids[i]);
            continue;
        }
        // The real plugin probes for hardware before registering its encoder.
        // Check both sides of that boundary, never substitute a production codec.
        g_assert_false(ready);
        const char *start = strstr(stream.launch, "! mpph264enc ");
        g_assert_nonnull(start);
        const char *end = strstr(start, "! h264parse");
        g_assert_nonnull(end);
        g_autofree char *left = g_strndup(stream.launch, start - stream.launch);
        g_autofree char *split = g_strconcat(left, "! fakesink ) ( fakesrc ", end, NULL);
        g_autoptr(GError) error = NULL;
        g_autoptr(GstElement) parts =
            gst_parse_launch_full(split, NULL, GST_PARSE_FLAG_FATAL_ERRORS, &error);
        g_assert_no_error(error);
        g_assert_nonnull(parts);
        g_print("PASS CM5 %s capture, RGA and RTP assembly; SKIP MPP encoder (no hardware)\n",
                ids[i]);
    }
}
