#pragma once
#include "config.h"

enum StartupPhase { WAITING, APPLYING, READY };

typedef struct {
    GMainLoop *loop;
    const char *epoch, *instance, *revision;
    GstElement *source, *sink;
    const CamioConfig *config;
    const char *calibration_sha256;
    gint phase, progress; /* Atomic across the streaming and main threads. */
    guint ticks;
    gboolean started, waiting_returns;
    /* Only the serialized publication pad updates frame identity. */
    gboolean have_offset;
    guint64 offset, frame_id, missing;
    int status;
} Capture;

void configure_capture_pool(GstElement *source);
GstPadProbeReturn publish(GstPad *pad, GstPadProbeInfo *info, gpointer data);
GstPadProbeReturn bind_mode(GstPad *pad, GstPadProbeInfo *info, gpointer data);
gboolean message(GstBus *bus, GstMessage *msg, gpointer data);
gboolean check_progress(gpointer data);
