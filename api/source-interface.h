#ifndef RKROBOT_CAMERA_SOURCE_INTERFACE_H
#define RKROBOT_CAMERA_SOURCE_INTERFACE_H
#include <gst/gst.h>
G_BEGIN_DECLS

#define RKROBOT_TYPE_CAMERA_SOURCE (rkrobot_camera_source_get_type())
G_DECLARE_INTERFACE(RkrobotCameraSource, rkrobot_camera_source, RKROBOT, CAMERA_SOURCE, GstElement)

/* Specs and strings are borrowed, immutable, and valid for the source lifetime.
 * properties is an exact allowlist of native GObject property names. Initial
 * controls use explicit YAML names and native GParamSpecs for type/range/enum;
 * they are not a second configuration store or arbitrary pipeline strings. */
typedef struct {
    const gchar *name;
    GParamSpec *spec;
} RkrobotCameraInitialControl;
typedef struct {
    const gchar *schema;
    const gchar *const *views;
    const gchar *const *properties;
    const RkrobotCameraInitialControl *initial_controls; /* NULL-name terminated */
} RkrobotCameraSourceInfo;

typedef enum {
    RKROBOT_CAMERA_SOURCE_UNSUPPORTED,
    RKROBOT_CAMERA_SOURCE_INVALID_ARGUMENT,
    RKROBOT_CAMERA_SOURCE_OUT_OF_RANGE,
    RKROBOT_CAMERA_SOURCE_BACKEND_FAILURE,
    RKROBOT_CAMERA_SOURCE_PARTIAL_APPLY
} RkrobotCameraSourceError;
#define RKROBOT_CAMERA_SOURCE_ERROR (rkrobot_camera_source_error_quark())
GQuark rkrobot_camera_source_error_quark(void);

struct _RkrobotCameraSourceInterface {
    GTypeInterface parent_iface;
    const RkrobotCameraSourceInfo *(*get_info)(RkrobotCameraSource *self);
    /* Read-only discovery; owned canonical identity. Does not start capture. */
    gchar *(*resolve)(RkrobotCameraSource *self, GError **error);
    /* Owned, non-floating a{sv} results; units and supported groups depend on the source. */
    GVariant *(*control_capabilities)(RkrobotCameraSource *self, GError **error);
    GVariant *(*read_control)(RkrobotCameraSource *self, gboolean white_balance, GError **error);
    gboolean (*write_control)(RkrobotCameraSource *self, GVariant *request, gboolean white_balance,
                              GError **error);
    /* One startup write after first valid frame. Empty map must be a no-op. */
    gboolean (*initialize)(RkrobotCameraSource *self, GVariant *initial, GError **error);
    gpointer reserved[4];
};

const RkrobotCameraSourceInfo *rkrobot_camera_source_get_info(RkrobotCameraSource *self);
gchar *rkrobot_camera_source_resolve(RkrobotCameraSource *self, GError **error);
GVariant *rkrobot_camera_source_control_capabilities(RkrobotCameraSource *self, GError **error);
GVariant *rkrobot_camera_source_read_control(RkrobotCameraSource *self, gboolean white_balance,
                                             GError **error);
gboolean rkrobot_camera_source_write_control(RkrobotCameraSource *self, GVariant *request,
                                             gboolean white_balance, GError **error);
gboolean rkrobot_camera_source_initialize(RkrobotCameraSource *self, GVariant *initial,
                                          GError **error);
G_END_DECLS
#endif
