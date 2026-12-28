// SPDX-License-Identifier: GPL-3.0-or-later
#include <gst/gst.h>
int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    g_assert_cmpint(argc, ==, 2);
    GError *error = nullptr;
    GstPlugin *plugin = gst_plugin_load_file(argv[1], &error);
    g_assert_no_error(error);
    g_assert_nonnull(plugin);
    g_assert_cmpstr(gst_plugin_get_license(plugin), ==, "GPL");
    gst_object_unref(plugin);
    GstElement *element = gst_element_factory_make("rkrobotrgascale", nullptr);
    g_assert_nonnull(element);
    auto *view_spec = g_object_class_find_property(G_OBJECT_GET_CLASS(element), "view");
    auto *scale_spec = g_object_class_find_property(G_OBJECT_GET_CLASS(element), "scale-divisor");
    g_assert_nonnull(view_spec);
    g_assert_nonnull(scale_spec);
    g_assert_true((view_spec->flags & GST_PARAM_MUTABLE_READY) != 0);
    g_assert_true((scale_spec->flags & GST_PARAM_MUTABLE_READY) != 0);
    gchar *view = nullptr;
    guint divisor = 0;
    g_object_get(element, "view", &view, "scale-divisor", &divisor, nullptr);
    g_assert_cmpstr(view, ==, "main");
    g_assert_cmpuint(divisor, ==, 2);
    g_free(view);
    g_object_set(element, "view", "stereo", "scale-divisor", 4u, nullptr);
    g_object_get(element, "view", &view, "scale-divisor", &divisor, nullptr);
    g_assert_cmpstr(view, ==, "stereo");
    g_assert_cmpuint(divisor, ==, 4);
    g_free(view);
    GstPad *sink = gst_element_get_static_pad(element, "sink");
    GstPad *src = gst_element_get_static_pad(element, "src");
    g_assert_nonnull(sink);
    g_assert_nonnull(src);
    gst_object_unref(sink);
    gst_object_unref(src);
    gst_object_unref(element);
    return 0;
}
