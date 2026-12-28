#include "publication.h"
#include <gst/allocators/gstdmabuf.h>
#include <rkrobot/frame-meta.h>
#include <rkrobot/source-interface.h>

// CAPS and buffers are serialized on the same sink pad, including renegotiation.
GstPadProbeReturn bind_mode(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    Capture *capture = data;
    GstEvent *event = GST_PAD_PROBE_INFO_EVENT(info);
    if (GST_EVENT_TYPE(event) == GST_EVENT_CAPS) {
        GstCaps *caps;
        gst_event_parse_caps(event, &caps);
        const CamioConfig *cfg = capture->config;
        capture->calibration_sha256 =
            gst_caps_is_subset(caps, cfg->calibration_caps) ? cfg->calibration_sha256 : NULL;
        if (!capture->calibration_sha256)
            g_printerr("CamIO: uncalibrated output mode\n");
    }
    return GST_PAD_PROBE_OK;
}

// Only fill in a missing pool suggestion on the return leg of ALLOCATION.
// v4l2src adds its driver minimum and streaming headroom to this value.
static GstPadProbeReturn raw_allocation(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    (void)pad;
    (void)data;
    GstQuery *query = GST_PAD_PROBE_INFO_QUERY(info);
    if (GST_QUERY_TYPE(query) != GST_QUERY_ALLOCATION || gst_query_get_n_allocation_pools(query))
        return GST_PAD_PROBE_OK;
    GstCaps *caps;
    gst_query_parse_allocation(query, &caps, NULL);
    if (caps && gst_caps_is_fixed(caps) &&
        gst_structure_has_name(gst_caps_get_structure(caps, 0), "video/x-raw"))
        gst_query_add_allocation_pool(query, NULL, 0, 6, 0);
    return GST_PAD_PROBE_OK;
}

void configure_capture_pool(GstElement *source)
{
    GstElementFactory *factory = gst_element_get_factory(source);
    if (!factory || g_strcmp0(GST_OBJECT_NAME(factory), "v4l2src"))
        return;
    g_autoptr(GstPad) pad = gst_element_get_static_pad(source, "src");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_QUERY_DOWNSTREAM | GST_PAD_PROBE_TYPE_PULL,
                      raw_allocation, NULL, NULL);
}

// Poll existing client references only during a stall. A connected peer
// without a buffer must not keep a silent device alive.
gboolean check_progress(gpointer data)
{
    Capture *capture = data;
    if (g_atomic_int_exchange(&capture->progress, 0)) {
        capture->started = TRUE;
        capture->waiting_returns = FALSE;
        capture->ticks = 0;
        return G_SOURCE_CONTINUE;
    }
    if (!capture->started) {
        if (++capture->ticks < 4)
            return G_SOURCE_CONTINUE;
        g_printerr("CamIO: startup timeout\n");
    } else {
        if (++capture->ticks < 2 && !capture->waiting_returns)
            return G_SOURCE_CONTINUE;
        gboolean held = FALSE;
        g_object_get(capture->sink, "has-outstanding", &held, NULL);
        if (held) {
            if (!capture->waiting_returns)
                g_printerr("CamIO: stalled with outstanding frames, waiting for returns\n");
            capture->waiting_returns = TRUE;
            capture->ticks = 0;
            return G_SOURCE_CONTINUE;
        }
        if (capture->waiting_returns) {
            capture->waiting_returns = FALSE;
            capture->ticks = 0;
        }
        if (capture->ticks < 5 || g_atomic_int_get(&capture->progress))
            return G_SOURCE_CONTINUE;
        g_printerr("CamIO: frame timeout without outstanding buffers\n");
    }
    capture->status = 1;
    g_main_loop_quit(capture->loop);
    return G_SOURCE_CONTINUE;
}

// Keep both native 64-bit offsets and modulo-32 camera sequences. A half-range
// jump is ambiguous. Never count publication attempts as captured frames.
static gboolean identify(Capture *capture, GstBuffer *buffer)
{
    const guint64 offset = GST_BUFFER_OFFSET(buffer);
    if (offset == GST_BUFFER_OFFSET_NONE)
        return FALSE;
    if (!capture->have_offset) {
        capture->have_offset = TRUE;
        capture->frame_id = offset;
    } else {
        guint64 delta = offset - capture->offset;
        if (offset <= G_MAXUINT32 && capture->offset <= G_MAXUINT32) {
            delta = (guint32)delta;
            if (delta > G_MAXINT32)
                return FALSE;
        } else if (offset < capture->offset) {
            return FALSE;
        }
        if (!delta || delta >= GST_BUFFER_OFFSET_NONE - capture->frame_id)
            return FALSE;
        if (delta > 1) {
            GST_BUFFER_FLAG_SET(buffer, GST_BUFFER_FLAG_DISCONT);
            capture->missing += delta - 1;
        }
        capture->frame_id += delta;
    }
    capture->offset = offset;
    return TRUE;
}

GstPadProbeReturn publish(GstPad *pad, GstPadProbeInfo *info, gpointer data)
{
    Capture *capture = data;
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(info);
    if (!gst_buffer_n_memory(buffer))
        goto invalid;
    for (guint i = 0; i < gst_buffer_n_memory(buffer); ++i)
        if (!gst_is_dmabuf_memory(gst_buffer_peek_memory(buffer, i)))
            goto invalid;
    const gint phase = g_atomic_int_get(&capture->phase);
    if (phase != READY) {
        if (phase == WAITING) {
            g_atomic_int_set(&capture->phase, APPLYING);
            gst_element_post_message(
                capture->source,
                gst_message_new_application(GST_OBJECT(capture->source),
                                            gst_structure_new_empty("camio-first-frame")));
        }
        return GST_PAD_PROBE_DROP;
    }
    GstBuffer *out = gst_buffer_make_writable(buffer);
    GST_PAD_PROBE_INFO_DATA(info) = out;
    if (!identify(capture, out)) {
        GST_ELEMENT_ERROR(capture->source, STREAM, FORMAT,
                          ("Invalid source offset %" G_GUINT64_FORMAT " after %" G_GUINT64_FORMAT,
                           GST_BUFFER_OFFSET(out), capture->offset),
                          (NULL));
        return GST_PAD_PROBE_DROP;
    }
    RkrobotCameraFrame frame = {capture->instance,
                                capture->epoch,
                                capture->frame_id,
                                capture->revision,
                                "publication",
                                "monotonic",
                                g_get_monotonic_time() * GST_USECOND,
                                capture->calibration_sha256};
    if (rkrobot_camera_frame_meta_add(out, &frame, NULL)) {
        g_atomic_int_set(&capture->progress, 1);
        return GST_PAD_PROBE_OK;
    }
invalid:
    GST_ELEMENT_ERROR(GST_ELEMENT(GST_OBJECT_PARENT(pad)), STREAM, FORMAT,
                      ("Expected a DMA-BUF frame with writable metadata"), (NULL));
    return GST_PAD_PROBE_DROP;
}

gboolean message(GstBus *bus, GstMessage *msg, gpointer data)
{
    Capture *capture = data;
    (void)bus;
    if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_APPLICATION &&
        GST_MESSAGE_SRC(msg) == GST_OBJECT(capture->source) &&
        gst_message_has_name(msg, "camio-first-frame") &&
        g_atomic_int_get(&capture->phase) == APPLYING) {
        g_autoptr(GError) error = NULL;
        if (rkrobot_camera_source_initialize(RKROBOT_CAMERA_SOURCE(capture->source),
                                             capture->config->controls, &error)) {
            g_atomic_int_set(&capture->phase, READY);
        } else {
            g_printerr("Startup controls: %s\n", error ? error->message : "failed");
            capture->status = 1;
            g_main_loop_quit(capture->loop);
        }
    } else if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *error = NULL;
        gst_message_parse_error(msg, &error, NULL);
        g_printerr("%s: %s\n", GST_OBJECT_NAME(msg->src), error->message);
        g_error_free(error);
        capture->status = 1;
        g_main_loop_quit(capture->loop);
    } else if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_EOS ||
               (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ELEMENT &&
                gst_message_has_name(msg, "camio-idle"))) {
        g_main_loop_quit(capture->loop);
    }
    return G_SOURCE_CONTINUE;
}
