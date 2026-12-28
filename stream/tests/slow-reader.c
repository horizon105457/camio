#include <gst/app/gstappsink.h>
#include <gst/video/video.h>
#include <rkrobot/frame-meta.h>

/* Limit pull rate without retaining any sample during the delay. */
int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (argc != 3 || (g_strcmp0(argv[2], "block") && g_strcmp0(argv[2], "latest")))
        return 2;
    rkrobot_camera_frame_meta_register();
    gst_video_meta_get_info();
    GError *error = NULL;
    GstElement *pipe = gst_parse_launch("rkrobotunixfdsrc name=src ! appsink name=sink "
                                        "max-buffers=1 sync=false enable-last-sample=false",
                                        &error);
    if (error)
        g_error("%s", error->message);
    GstElement *source = gst_bin_get_by_name(GST_BIN(pipe), "src");
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipe), "sink");
    g_object_set(source, "socket-path", argv[1], NULL);
    g_object_set(sink, "drop", g_str_equal(argv[2], "latest"), NULL);
    if (gst_element_set_state(pipe, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE)
        return 1;
    for (;;) {
        GstSample *sample = gst_app_sink_try_pull_sample(GST_APP_SINK(sink), GST_SECOND);
        if (!sample)
            return 1;
        RkrobotCameraFrame info;
        if (!rkrobot_camera_frame_meta_read(gst_sample_get_buffer(sample), &info, &error))
            g_error("missing frame identity");
        guint64 seq = info.frame_id;
        guint64 age_us = g_get_monotonic_time() - info.timestamp_ns / 1000;
        gst_sample_unref(sample);
        g_print("%" G_GUINT64_FORMAT " %" G_GUINT64_FORMAT "\n", seq, age_us);
        g_usleep(200000);
    }
}
