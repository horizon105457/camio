#include "uvc.h"
#include <rkrobot/sensor-frame.h>
#include <string.h>

// CLI presets only. YAML processing uses native GStreamer fragments.
typedef struct {
    const char *name, *mode, *caps, *transform;
} Route;

static const Route *route(const char *format)
{
    static const Route routes[] = {
        {"NV12", "dmabuf", "video/x-raw,format=NV12", ""},
        {"MJPEG", "mmap", "image/jpeg,parsed=true",
         "mppjpegdec format=NV12 ! video/x-raw,format=NV12 ! "},
        {"YUYV", "dmabuf", "video/x-raw,format=YUY2", "rkrobotrgascale scale-divisor=1 ! "},
    };
    if (!format)
        return &routes[0];
    if (!g_ascii_strcasecmp(format, "YUY2"))
        format = "YUYV";
    if (!g_ascii_strcasecmp(format, "MJPG"))
        format = "MJPEG";
    for (guint i = 0; i < G_N_ELEMENTS(routes); ++i)
        if (!g_ascii_strcasecmp(format, routes[i].name))
            return &routes[i];
    return NULL;
}

gboolean uvc_format_valid(const char *format) { return route(format) != NULL; }

GstElement *uvc_pipeline(const char *format, int width, int height, int fps)
{
    const Route *r = route(format);
    if (!r)
        return NULL;
    g_autofree char *spec = g_strdup_printf(
        "v4l2src name=source io-mode=%s ! %s,width=%d,height=%d,framerate=%d/1 ! "
        "%srkrobotunixfdsink name=publish sync=false async=false enable-last-sample=false",
        r->mode, r->caps, width, height, fps, r->transform);
    g_autoptr(GError) error = NULL;
    GstElement *pipeline = gst_parse_launch_full(spec, NULL, GST_PARSE_FLAG_FATAL_ERRORS, &error);
    if (!pipeline)
        g_printerr("CamIO: %s: %s\n", r->name, error ? error->message : "cannot link UVC pipeline");
    return pipeline;
}

// GstVideoDecoder copies untagged input metadata to the matching output.
// Do not retain the input frame or rely on decoder-local frame numbers.
GstPadProbeReturn uvc_identity(GstPad *pad, GstPadProbeInfo *probe, gpointer decoder)
{
    GstBuffer *buffer = gst_buffer_make_writable(GST_PAD_PROBE_INFO_BUFFER(probe));
    GST_PAD_PROBE_INFO_DATA(probe) = buffer;
    g_autoptr(GError) error = NULL;
    RkrobotCaptureIdentity id = {GST_BUFFER_OFFSET(buffer), GST_BUFFER_PTS(buffer),
                                 GST_BUFFER_DURATION(buffer)};
    if (GST_PAD_IS_SINK(pad)) {
        if (rkrobot_capture_identity_meta_add(buffer, &id, &error))
            return GST_PAD_PROBE_OK;
    } else if (rkrobot_capture_identity_meta_read(buffer, &id, &error) &&
               id.pts == GST_BUFFER_PTS(buffer) &&
               gst_buffer_remove_meta(
                   buffer,
                   gst_buffer_get_meta(buffer, rkrobot_capture_identity_meta_register()->api))) {
        GST_BUFFER_OFFSET(buffer) = id.sequence;
        GST_BUFFER_OFFSET_END(buffer) = id.sequence + 1;
        return GST_PAD_PROBE_OK;
    }
    GST_ELEMENT_ERROR(decoder, STREAM, FORMAT,
                      ("Cannot associate MJPEG frame: %s",
                       error ? error->message : "decoder PTS or metadata mismatch"),
                      (NULL));
    return GST_PAD_PROBE_DROP;
}

void uvc_bind_decoders(GstElement *pipeline, GstElement *source)
{
    // SCAM already restores capture identity in its stereo view transform.
    GstElementFactory *factory = gst_element_get_factory(source);
    if (!factory || strcmp(GST_OBJECT_NAME(factory), "v4l2src"))
        return;
    g_autoptr(GstIterator) it =
        gst_bin_iterate_all_by_element_factory_name(GST_BIN(pipeline), "mppjpegdec");
    GValue item = G_VALUE_INIT;
    while (gst_iterator_next(it, &item) == GST_ITERATOR_OK) {
        GstElement *decoder = g_value_get_object(&item);
        g_autoptr(GstPad) sink = gst_element_get_static_pad(decoder, "sink");
        g_autoptr(GstPad) src = gst_element_get_static_pad(decoder, "src");
        gst_pad_add_probe(sink, GST_PAD_PROBE_TYPE_BUFFER, uvc_identity, decoder, NULL);
        gst_pad_add_probe(src, GST_PAD_PROBE_TYPE_BUFFER, uvc_identity, decoder, NULL);
        g_value_unset(&item);
    }
}
