#include "publication.h"
#include "uvc.h"
#include <rkrobot/source-interface.h>
#include <fcntl.h>
#include <stdio.h>
#include <glib-unix.h>
#include <gst/video/video.h>
#include <rkrobot/frame-meta.h>
#include <rkrobot/sensor-frame.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

static gboolean stop(gpointer loop)
{
    g_main_loop_quit(loop);
    return G_SOURCE_CONTINUE;
}

typedef struct {
    const char *device;
    const char *socket;
    int width, height, fps;
    int max_inflight;
    char *config, *instance, *format;
    CamioConfig *selected;
} Options;

static gboolean parse_options(int argc, char **argv, Options *options)
{
    if (argc == 6) {
        guint64 mode[3];
        for (int i = 0; i < 3; ++i)
            if (!g_ascii_string_to_unsigned(argv[3 + i], 10, 1, G_MAXINT, &mode[i], NULL))
                return FALSE;
        options->width = mode[0];
        options->height = mode[1];
        options->fps = mode[2];
    } else if (argc != 4 || g_strcmp0(argv[3], "scam")) {
        return FALSE;
    }
    options->device = argv[1];
    options->socket = argv[2];
    return TRUE;
}

// Keep the lock on the opened device across the entire pipeline lifetime.
static int lock_device(const char *device)
{
    int fd = open(device, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    struct stat node;
    if (fd < 0)
        return -1;
    if (fstat(fd, &node) || !S_ISCHR(node.st_mode) || major(node.st_rdev) != 81 ||
        flock(fd, LOCK_EX | LOCK_NB)) {
        close(fd);
        return -1;
    }
    return fd;
}

static GstElement *build_pipeline(const Options *options)
{
    if (options->width)
        return uvc_pipeline(options->format, options->width, options->height, options->fps);
    g_autoptr(GError) error = NULL;
    GstElement *pipeline =
        gst_parse_launch_full("rkrobotscamsrc name=source ! rkrobotunixfdsink name=publish "
                              "sync=false async=false enable-last-sample=false",
                              NULL, GST_PARSE_FLAG_FATAL_ERRORS, &error);
    if (!pipeline)
        g_printerr("CamIO: %s\n", error ? error->message : "cannot link SCAM pipeline");
    return pipeline;
}

static int lock_input(GstElement *source)
{
    if (!RKROBOT_IS_CAMERA_SOURCE(source)) {
        g_autofree char *path = NULL;
        GParamSpec *spec = g_object_class_find_property(G_OBJECT_GET_CLASS(source), "device");
        if (!spec || !G_IS_PARAM_SPEC_STRING(spec) || !(spec->flags & G_PARAM_READABLE))
            return -1;
        g_object_get(source, "device", &path, NULL);
        return path ? lock_device(path) : -1;
    }
    g_autoptr(GError) error = NULL;
    g_autofree char *id = rkrobot_camera_source_resolve(RKROBOT_CAMERA_SOURCE(source), &error);
    unsigned int maj, min;
    if (!id || sscanf(id, "v4l2:%u:%u", &maj, &min) != 2) {
        g_printerr("%s\n", error ? error->message : "Cannot resolve V4L2 identity");
        return -1;
    }
    g_autofree char *path = g_strdup_printf("/dev/char/%u:%u", maj, min);
    return lock_device(path);
}

static int run(const Options *options)
{
    CamioConfig *selected = options->selected;
    g_autoptr(GstElement) pipeline =
        selected->pipeline ? gst_object_ref(selected->pipeline) : build_pipeline(options);
    if (!pipeline)
        return 1;
    g_autoptr(GstElement) sink = gst_bin_get_by_name(GST_BIN(pipeline), "publish");
    g_autoptr(GstElement) source = gst_bin_get_by_name(GST_BIN(pipeline), "source");
    if (options->device)
        g_object_set(source, "device", options->device, NULL);
    uvc_bind_decoders(pipeline, source);
    int fd = options->device ? lock_device(options->device) : lock_input(source);
    if (fd < 0) {
        g_printerr("V4L2 capture node unavailable or already owned\n");
        return 1;
    }
    g_object_set(sink, "socket-path", options->socket, NULL);
    g_autofree char *pid = g_strdup_printf("%ld", (long)getpid());
    if (g_strcmp0(g_getenv("LISTEN_PID"), pid) == 0) {
        if (g_strcmp0(g_getenv("LISTEN_FDS"), "1") != 0) {
            close(fd);
            return 1;
        }
        g_object_set(sink, "listen-fd", 3, NULL);
    }
    if (options->max_inflight > 0)
        g_object_set(sink, "max-inflight", (guint)options->max_inflight, NULL);
    g_autoptr(GMainLoop) loop = g_main_loop_new(NULL, FALSE);
    g_autofree char *epoch = g_uuid_string_random();
    Capture capture = {.loop = loop,
                       .epoch = epoch,
                       .source = source,
                       .sink = sink,
                       .config = selected,
                       .phase = selected->controls ? WAITING : READY,
                       .instance = options->instance ? options->instance : "camera",
                       .revision = selected->revision ? selected->revision : "camio-v1"};
    g_autoptr(GstPad) pad = gst_element_get_static_pad(sink, "sink");
    configure_capture_pool(source);
    if (selected->calibration_caps)
        gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM, bind_mode, &capture, NULL);
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, publish, &capture, NULL);
    guint timer = g_timeout_add_seconds(2, check_progress, &capture);
    g_autoptr(GstBus) bus = gst_element_get_bus(pipeline);
    guint watch = gst_bus_add_watch(bus, message, &capture);
    guint term = g_unix_signal_add(SIGTERM, stop, capture.loop);
    guint interrupt = g_unix_signal_add(SIGINT, stop, capture.loop);
    if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        g_autoptr(GstMessage) msg = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
        if (msg) {
            message(bus, msg, &capture);
        }
        capture.status = 1;
    } else {
        g_main_loop_run(capture.loop);
    }
    gst_element_set_state(pipeline, GST_STATE_NULL);
    if (capture.missing)
        g_printerr("CamIO: missing source offsets: %" G_GUINT64_FORMAT "\n", capture.missing);
    g_source_remove(timer);
    g_source_remove(watch);
    g_source_remove(term);
    g_source_remove(interrupt);
    close(fd);
    return capture.status;
}

int main(int argc, char **argv)
{
    g_auto(CamioConfig) selected = {0};
    Options options = {.max_inflight = -1, .selected = &selected};
    GOptionEntry entries[] = {
        {"format", 0, 0, G_OPTION_ARG_STRING, &options.format, "UVC capture format (default NV12)",
         "NV12|MJPEG|YUYV"},
        {"config", 0, 0, G_OPTION_ARG_FILENAME, &options.config, "CamIO YAML", "FILE"},
        {"instance", 0, 0, G_OPTION_ARG_STRING, &options.instance, "Named input", "NAME"},
        {"max-inflight", 0, 0, G_OPTION_ARG_INT, &options.max_inflight,
         "Maximum outstanding frames per client (at least 2)", "N"},
        {NULL}};
    g_autoptr(GOptionContext) parser =
        g_option_context_new("DEVICE SOCKET {WIDTH HEIGHT FPS | scam}");
    g_option_context_add_main_entries(parser, entries, NULL);
    g_option_context_add_group(parser, gst_init_get_option_group());
    g_autoptr(GError) error = NULL;
    if (!g_option_context_parse(parser, &argc, &argv, &error) ||
        (options.format &&
         (options.config || options.instance || argc != 6 || !uvc_format_valid(options.format))) ||
        (options.max_inflight != -1 && options.max_inflight < 2) ||
        ((options.config || options.instance) ? argc != 1 : !parse_options(argc, argv, &options))) {
        g_printerr("%s\n", error ? error->message : "Invalid capture parameters. See --help.");
        return 2;
    }
    gst_video_meta_get_info();
    rkrobot_camera_frame_meta_register();
    rkrobot_sensor_frame_meta_register();
    if (options.config || options.instance) {
        if (!camio_load(options.config, options.instance, FALSE, &selected))
            return 2;
        options.socket = selected.socket;
    }
    int status = run(&options);
    g_free(options.format);
    g_free(options.config);
    g_free(options.instance);
    return status;
}
