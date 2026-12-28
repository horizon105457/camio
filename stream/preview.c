#include "config.h"
#include <gst/rtsp-server/rtsp-server.h>
#include <gst/video/video.h>
#include <rkrobot/frame-meta.h>
#include <rkrobot/sensor-frame.h>
#include <glib-unix.h>

static void released(GstRTSPMedia *media, gpointer unused) { g_debug("preview unprepared\n"); }
static void configure(GstRTSPMediaFactory *factory, GstRTSPMedia *media, gpointer path)
{
    g_autoptr(GstElement) bin = gst_rtsp_media_get_element(media);
    g_autoptr(GstElement) receiver = gst_bin_get_by_name(GST_BIN(bin), "receiver");
    if (!receiver) {
        GST_ELEMENT_ERROR(bin, CORE, MISSING_PLUGIN, ("Expected a UnixFD receiver"), (NULL));
        return;
    }
    CamioConfig *selected = path;
    g_object_set(receiver, "socket-path", selected->socket, NULL);
    camio_select_frames(receiver, selected->every);
    g_signal_connect(media, "unprepared", G_CALLBACK(released), NULL);
    g_debug("preview constructed\n");
}
static gboolean stop(gpointer loop)
{
    g_main_loop_quit(loop);
    return G_SOURCE_CONTINUE;
}

int main(int argc, char **argv)
{
    g_autofree char *file = NULL;
    g_autofree char *instance = NULL;
    GOptionEntry entries[] = {
        {"config", 0, 0, G_OPTION_ARG_FILENAME, &file, "CamIO YAML", "FILE"},
        {"instance", 0, 0, G_OPTION_ARG_STRING, &instance, "Named input", "NAME"},
        {NULL}};
    g_autoptr(GOptionContext) parser = g_option_context_new("SOCKET PORT");
    g_option_context_add_main_entries(parser, entries, NULL);
    g_option_context_add_group(parser, gst_init_get_option_group());
    if (!g_option_context_parse(parser, &argc, &argv, NULL))
        return 2;
    rkrobot_camera_frame_meta_register();
    rkrobot_sensor_frame_meta_register();
    gst_video_meta_get_info();
    g_auto(CamioConfig) selected = {0};
    if (file || instance) {
        if (argc != 1 || !camio_load(file, instance, TRUE, &selected))
            return 2;
    } else {
        guint64 port;
        if (argc != 3 || !g_ascii_string_to_unsigned(argv[2], 10, 1, 65535, &port, NULL))
            return 2;
        selected.socket = g_strdup(argv[1]);
        selected.port = g_strdup(argv[2]);
        selected.address = g_strdup("127.0.0.1");
        selected.mount = g_strdup("/front/preview");
    }
    GstRTSPServer *server = gst_rtsp_server_new();
    gst_rtsp_server_set_address(server, selected.address);
    gst_rtsp_server_set_service(server, selected.port);
    GstRTSPMountPoints *mounts = gst_rtsp_server_get_mount_points(server);
    GstRTSPMediaFactory *factory = gst_rtsp_media_factory_new();
    gst_rtsp_media_factory_set_launch(
        factory,
        selected.launch
            ? selected.launch
            : "( rkrobotunixfdsrc name=receiver ! "
              "queue max-size-buffers=2 max-size-time=0 max-size-bytes=0 leaky=downstream ! "
              "x264enc tune=zerolatency speed-preset=ultrafast key-int-max=12 bitrate=500 ! "
              "rtph264pay name=pay0 pt=96 config-interval=-1 )");
    gst_rtsp_media_factory_set_shared(factory, TRUE);
    g_signal_connect(factory, "media-configure", G_CALLBACK(configure), &selected);
    gst_rtsp_mount_points_add_factory(mounts, selected.mount, factory);
    g_object_unref(mounts);
    guint listener = gst_rtsp_server_attach(server, NULL);
    if (!listener) {
        g_printerr("cannot bind RTSP listener on %s:%s\n", selected.address, selected.port);
        g_object_unref(server);
        return 1;
    }
    GMainLoop *loop = g_main_loop_new(NULL, FALSE);
    guint term = g_unix_signal_add(SIGTERM, stop, loop);
    guint interrupt = g_unix_signal_add(SIGINT, stop, loop);
    g_print("listening\n");
    g_main_loop_run(loop);
    g_source_remove(listener);
    g_source_remove(term);
    g_source_remove(interrupt);
    g_main_loop_unref(loop);
    g_object_unref(server);
    return 0;
}
