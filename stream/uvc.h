#pragma once
#include <gst/gst.h>

G_BEGIN_DECLS
gboolean uvc_format_valid(const char *format);
GstElement *uvc_pipeline(const char *format, int width, int height, int fps);
void uvc_bind_decoders(GstElement *pipeline, GstElement *source);
GstPadProbeReturn uvc_identity(GstPad *pad, GstPadProbeInfo *probe, gpointer decoder);
G_END_DECLS
