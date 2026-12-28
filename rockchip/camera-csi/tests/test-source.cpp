// Native source registration/configuration boundary; no camera is opened.
#include <rkrobot/source-interface.h>
#include <gst/gst.h>
#include <cstring>
// Send the allocation query through the internal filter and ghost pad.
static gboolean answer(GstPad *, GstObject *, GstQuery *query)
{
    if (GST_QUERY_TYPE(query) != GST_QUERY_ALLOCATION)
        return FALSE;
    g_assert_cmpuint(gst_query_get_n_allocation_pools(query), ==, 0);
    gboolean supplied;
    gst_query_parse_allocation(query, nullptr, &supplied);
    if (supplied)
        gst_query_add_allocation_pool(query, nullptr, 1024, 4, 8);
    return TRUE;
}

static void allocation(GstElement *source)
{
    g_object_set(source, "capture-buffers", 17u, nullptr);
    auto *ghost = gst_element_get_static_pad(source, "src");
    auto *pad = gst_ghost_pad_get_target(GST_GHOST_PAD(ghost));
    auto *peer = gst_pad_new("peer", GST_PAD_SINK);
    gst_pad_set_query_function(peer, answer);
    g_assert_true(gst_pad_set_active(peer, TRUE));
    g_assert_true(gst_pad_set_active(ghost, TRUE));
    g_assert_cmpint(gst_pad_link_full(ghost, peer, GST_PAD_LINK_CHECK_NOTHING), ==,
                    GST_PAD_LINK_OK);
    for (int i = 0; i < 2; ++i) {
        auto *query = gst_query_new_allocation(nullptr, i);
        g_assert_true(gst_pad_peer_query(pad, query));
        g_assert_cmpuint(gst_query_get_n_allocation_pools(query), ==, 1);
        g_assert_cmpuint(gst_query_get_n_allocation_metas(query), ==, 0);
        guint min;
        gst_query_parse_nth_allocation_pool(query, 0, nullptr, nullptr, &min, nullptr);
        g_assert_cmpuint(min, ==, i ? 4 : 17);
        gst_query_unref(query);
    }
    gst_pad_unlink(ghost, peer);
    gst_pad_set_active(ghost, FALSE);
    gst_pad_set_active(peer, FALSE);
    gst_object_unref(peer);
    gst_object_unref(pad);
    gst_object_unref(ghost);
    g_print("PASS CSI allocation hint and downstream priority\n");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    g_assert_cmpint(argc, ==, 2);
    GError *error = nullptr;
    GstPlugin *plugin = gst_plugin_load_file(argv[1], &error);
    g_assert_no_error(error);
    g_assert_nonnull(plugin);
    GstElement *source = gst_element_factory_make("rkrobotcsisrc", nullptr);
    g_assert_nonnull(source);
    g_assert_true(RKROBOT_IS_CAMERA_SOURCE(source));
    allocation(source);
    auto *camera = RKROBOT_CAMERA_SOURCE(source);
    const auto *info = rkrobot_camera_source_get_info(camera);
    g_assert_nonnull(info);
    g_assert_cmpstr(info->schema, ==, "video-v1");
    g_assert_cmpstr(info->views[0], ==, "main");
    g_assert_null(info->views[1]);
    for (const char *const *name = info->properties; *name; ++name)
        g_assert_nonnull(g_object_class_find_property(G_OBJECT_GET_CLASS(source), *name));
    g_assert_null(g_object_class_find_property(G_OBJECT_GET_CLASS(source), "platform-path"));
    // Empty startup controls never apply old implicit exposure/WB defaults.
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    GVariant *initial = g_variant_ref_sink(g_variant_builder_end(&b));
    g_assert_true(rkrobot_camera_source_initialize(camera, initial, &error));
    g_assert_no_error(error);
    g_variant_unref(initial);
    // Incomplete manual group is rejected before any hardware read/write.
    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&b, "{sv}", "exposure_mode", g_variant_new_string("manual"));
    initial = g_variant_ref_sink(g_variant_builder_end(&b));
    g_assert_false(rkrobot_camera_source_initialize(camera, initial, &error));
    g_assert_error(error, RKROBOT_CAMERA_SOURCE_ERROR, RKROBOT_CAMERA_SOURCE_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_variant_unref(initial);
    // Missing required dimensions fail before any platform library is loaded.
    gchar *identity = rkrobot_camera_source_resolve(camera, &error);
    g_assert_null(identity);
    g_assert_error(error, RKROBOT_CAMERA_SOURCE_ERROR, RKROBOT_CAMERA_SOURCE_INVALID_ARGUMENT);
    g_clear_error(&error);
    g_assert_cmpint(gst_element_set_state(source, GST_STATE_NULL), !=, GST_STATE_CHANGE_FAILURE);
    gst_object_unref(source);
    gst_object_unref(plugin);
    return 0;
}
