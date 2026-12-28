#include "source-interface.h"
G_DEFINE_INTERFACE(RkrobotCameraSource, rkrobot_camera_source, GST_TYPE_ELEMENT)
static void rkrobot_camera_source_default_init(RkrobotCameraSourceInterface *iface) { (void)iface; }
GQuark rkrobot_camera_source_error_quark(void)
{
    return g_quark_from_static_string("rkrobot-camera-source-error");
}
static void unsupported(GError **error)
{
    g_set_error_literal(error, RKROBOT_CAMERA_SOURCE_ERROR, RKROBOT_CAMERA_SOURCE_UNSUPPORTED,
                        "selected source does not support this operation");
}
const RkrobotCameraSourceInfo *rkrobot_camera_source_get_info(RkrobotCameraSource *self)
{
    g_return_val_if_fail(RKROBOT_IS_CAMERA_SOURCE(self), NULL);
    RkrobotCameraSourceInterface *iface = RKROBOT_CAMERA_SOURCE_GET_IFACE(self);
    return iface->get_info ? iface->get_info(self) : NULL;
}
gchar *rkrobot_camera_source_resolve(RkrobotCameraSource *self, GError **error)
{
    g_return_val_if_fail(RKROBOT_IS_CAMERA_SOURCE(self), NULL);
    RkrobotCameraSourceInterface *iface = RKROBOT_CAMERA_SOURCE_GET_IFACE(self);
    if (iface->resolve)
        return iface->resolve(self, error);
    unsupported(error);
    return NULL;
}
GVariant *rkrobot_camera_source_control_capabilities(RkrobotCameraSource *self, GError **error)
{
    g_return_val_if_fail(RKROBOT_IS_CAMERA_SOURCE(self), NULL);
    RkrobotCameraSourceInterface *iface = RKROBOT_CAMERA_SOURCE_GET_IFACE(self);
    if (iface->control_capabilities)
        return iface->control_capabilities(self, error);
    unsupported(error);
    return NULL;
}
GVariant *rkrobot_camera_source_read_control(RkrobotCameraSource *self, gboolean white_balance,
                                             GError **error)
{
    g_return_val_if_fail(RKROBOT_IS_CAMERA_SOURCE(self), NULL);
    RkrobotCameraSourceInterface *iface = RKROBOT_CAMERA_SOURCE_GET_IFACE(self);
    if (iface->read_control)
        return iface->read_control(self, white_balance, error);
    unsupported(error);
    return NULL;
}
gboolean rkrobot_camera_source_write_control(RkrobotCameraSource *self, GVariant *request,
                                             gboolean white_balance, GError **error)
{
    g_return_val_if_fail(RKROBOT_IS_CAMERA_SOURCE(self), FALSE);
    RkrobotCameraSourceInterface *iface = RKROBOT_CAMERA_SOURCE_GET_IFACE(self);
    if (iface->write_control)
        return iface->write_control(self, request, white_balance, error);
    unsupported(error);
    return FALSE;
}
gboolean rkrobot_camera_source_initialize(RkrobotCameraSource *self, GVariant *initial,
                                          GError **error)
{
    g_return_val_if_fail(RKROBOT_IS_CAMERA_SOURCE(self), FALSE);
    if (!initial || !g_variant_is_of_type(initial, G_VARIANT_TYPE_VARDICT)) {
        g_set_error_literal(error, RKROBOT_CAMERA_SOURCE_ERROR,
                            RKROBOT_CAMERA_SOURCE_INVALID_ARGUMENT,
                            "initial controls must be a dictionary");
        return FALSE;
    }
    if (!g_variant_n_children(initial))
        return TRUE;
    RkrobotCameraSourceInterface *iface = RKROBOT_CAMERA_SOURCE_GET_IFACE(self);
    if (iface->initialize)
        return iface->initialize(self, initial, error);
    unsupported(error);
    return FALSE;
}
