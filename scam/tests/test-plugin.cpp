#include <rkrobot/source-interface.h>
#include <gst/gst.h>
#include <iostream>
#include <stdexcept>
int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (argc != 2)
        return 2;
    GError *error = nullptr;
    GstPlugin *plugin = gst_plugin_load_file(argv[1], &error);
    if (!plugin) {
        std::cerr << (error ? error->message : "plugin load failed") << '\n';
        g_clear_error(&error);
        return 1;
    }
    g_assert_cmpstr(gst_plugin_get_license(plugin), ==, "GPL");
    g_assert_cmpstr(gst_plugin_get_package(plugin), ==, "CamIO");
    GstElement *source = gst_element_factory_make("rkrobotscamsrc", nullptr);
    if (!source || !RKROBOT_IS_CAMERA_SOURCE(source))
        return 1;
    auto *info = rkrobot_camera_source_get_info(RKROBOT_CAMERA_SOURCE(source));
    bool ok = info && g_str_equal(info->schema, "stereo-imu-v2") &&
              g_str_equal(info->views[0], "left") && g_str_equal(info->views[2], "stereo");
    g_assert_cmpstr(info->initial_controls[0].name, ==, "exposure_uvc_code");
    g_assert_cmpstr(info->initial_controls[1].name, ==, "gain_uvc_code");
    g_assert_cmpstr(info->initial_controls[2].name, ==, "white_balance_temperature_kelvin");
    g_assert_null(info->initial_controls[3].name);
    GParamSpec *width = g_object_class_find_property(G_OBJECT_GET_CLASS(source), "width");
    ok = ok && G_IS_PARAM_SPEC_UINT(width) && G_PARAM_SPEC_UINT(width)->minimum == 4000 &&
         G_PARAM_SPEC_UINT(width)->maximum == 4000;
    gchar *identity = rkrobot_camera_source_resolve(RKROBOT_CAMERA_SOURCE(source), &error);
    ok = ok && !identity && error;
    g_free(identity);
    g_clear_error(&error);
    GVariantBuilder builder;
    g_variant_builder_init(&builder, G_VARIANT_TYPE_VARDICT);
    GVariant *empty = g_variant_ref_sink(g_variant_builder_end(&builder));
    ok = ok && rkrobot_camera_source_initialize(RKROBOT_CAMERA_SOURCE(source), empty, &error);
    g_variant_unref(empty);
    g_clear_error(&error);
    g_variant_builder_init(&builder, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&builder, "{sv}", "exposure_uvc_code", g_variant_new_uint32(116));
    GVariant *partial = g_variant_ref_sink(g_variant_builder_end(&builder));
    g_assert_false(
        rkrobot_camera_source_initialize(RKROBOT_CAMERA_SOURCE(source), partial, &error));
    g_assert_error(error, RKROBOT_CAMERA_SOURCE_ERROR, RKROBOT_CAMERA_SOURCE_INVALID_ARGUMENT);
    g_variant_unref(partial);
    g_clear_error(&error);
    GVariant *caps =
        rkrobot_camera_source_control_capabilities(RKROBOT_CAMERA_SOURCE(source), &error);
    g_assert_no_error(error);
    g_assert_nonnull(caps);
    g_assert_false(g_variant_is_floating(caps));
    for (const char *name : {"exposure", "white_balance"}) {
        GVariant *group = g_variant_lookup_value(caps, name, G_VARIANT_TYPE_VARDICT);
        g_assert_nonnull(group);
        gboolean supported = TRUE;
        g_assert_true(g_variant_lookup(group, "supported", "b", &supported));
        g_assert_false(supported);
        g_variant_unref(group);
    }
    g_variant_unref(caps);
    gst_object_unref(source);
    gst_object_unref(plugin);
    if (!ok)
        return 1;
    std::cout << "PASS SCAM native source discovery/empty controls/device rejection\n";
}
