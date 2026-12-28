#pragma once
#include <gst/gst.h>

G_BEGIN_DECLS
typedef struct {
    gchar *socket, *revision, *calibration_sha256;
    GstCaps *calibration_caps;
    GstElement *pipeline;
    GVariant *controls;
    gchar *launch, *address, *port, *mount;
    guint every;
} CamioConfig;

void camio_config_clear(CamioConfig *config);
G_DEFINE_AUTO_CLEANUP_CLEAR_FUNC(CamioConfig, camio_config_clear)
gboolean camio_load(const char *file, const char *instance, gboolean preview, CamioConfig *out);
void camio_select_frames(GstElement *receiver, guint every);
G_END_DECLS
