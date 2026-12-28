#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <rkrobot/frame-meta.h>
#include <unistd.h>

/* Keep N samples alive, then wait for the harness to terminate the process.
 * No additional frames are retained in an application queue. */
int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    guint64 target;
    if (argc != 3 || !g_ascii_string_to_unsigned(argv[2], 10, 1, 256, &target, NULL))
        return 2;
    rkrobot_camera_frame_meta_register();
    gst_video_meta_get_info();
    GError *error = NULL;
    GstElement *pipeline =
        gst_parse_launch("rkrobotunixfdsrc name=src ! appsink name=sink "
                         "drop=true max-buffers=1 sync=false enable-last-sample=false",
                         &error);
    if (error)
        g_error("%s", error->message);
    GstElement *src = gst_bin_get_by_name(GST_BIN(pipeline), "src");
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipeline), "sink");
    g_object_set(src, "socket-path", argv[1], NULL);
    gst_element_set_state(pipeline, GST_STATE_PLAYING);
    GPtrArray *held = g_ptr_array_new_with_free_func((GDestroyNotify)gst_sample_unref);
    for (;;) {
        GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), GST_SECOND / 4);
        if (!sample)
            continue;
        if (held->len < target) {
            g_ptr_array_add(held, sample);
            g_print("held %u\n", held->len);
        } else {
            gst_sample_unref(sample);
        }
    }
}
