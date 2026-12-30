// SPDX-License-Identifier: GPL-3.0-or-later
#include "layout.hpp"
#include "heap.hpp"
#include "native.hpp"
#include <rkrobot/frame-meta.h>
#include <rkrobot/sensor-frame.h>
#include <gst/base/gstbasetransform.h>

struct RkRobotScale {
    GstBaseTransform parent;
    GstVideoInfo input;
    NativeRga *native;
    Geometry geometry;
    gchar *view;
    guint divisor;
};
struct RkRobotScaleClass {
    GstBaseTransformClass parent;
};
G_DEFINE_TYPE(RkRobotScale, rk_robot_scale, GST_TYPE_BASE_TRANSFORM)
enum { PROP_ZERO, PROP_VIEW, PROP_DIVISOR };
static GstStaticPadTemplate sink_template =
    GST_STATIC_PAD_TEMPLATE("sink", GST_PAD_SINK, GST_PAD_ALWAYS,
                            GST_STATIC_CAPS("video/"
                                            "x-raw,format=(string){NV12,YUY2},width=[160,8128],"
                                            "height=[4,8128],interlace-mode=progressive"));
static GstStaticPadTemplate src_template = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS(
        "video/x-raw,format=NV12,width=[80,8128],height=[2,8128],interlace-mode=progressive"));
static const char *view_mode(ImageView view)
{
    switch (view) {
    case ImageView::Left:
        return "left";
    case ImageView::Right:
        return "right";
    case ImageView::Stereo:
        return "side-by-side";
    default:
        return "mono";
    }
}
static bool mode(const GstStructure *s, ImageView view)
{
    const char *value = gst_structure_get_string(s, "multiview-mode");
    gint views = 1;
    if (gst_structure_has_field(s, "views") && !gst_structure_get_int(s, "views", &views))
        return false;
    return views == (view == ImageView::Stereo ? 2 : 1) &&
           g_str_equal(value ? value : "mono", view_mode(view));
}
static void set_mode(GstStructure *s, ImageView view)
{
    gst_structure_set(s, "multiview-mode", G_TYPE_STRING, view_mode(view), "views", G_TYPE_INT,
                      view == ImageView::Stereo ? 2 : 1, nullptr);
    gst_structure_remove_field(s, "multiview-flags");
}
static GstCaps *transform_caps(GstBaseTransform *base, GstPadDirection direction, GstCaps *caps,
                               GstCaps *filter)
{
    auto *self = reinterpret_cast<RkRobotScale *>(base);
    const auto view = image_view(self->view);
    auto *result = gst_caps_new_empty();
    if (view == ImageView::Invalid || !self->divisor || (self->divisor & (self->divisor - 1)) ||
        self->divisor > 8)
        return result;
    const bool forward = direction == GST_PAD_SINK;
    const auto input_view = view == ImageView::Main ? view : ImageView::Stereo;
    const guint width_factor =
        self->divisor * ((view == ImageView::Left || view == ImageView::Right) ? 2 : 1);
    for (guint i = 0; i < gst_caps_get_size(caps); ++i) {
        const auto *original = gst_caps_get_structure(caps, i);
        if (gst_structure_has_field(original, "drm-format") ||
            gst_structure_has_field(original, "modifier"))
            continue;
        // ANY/range template queries may omit the mode; fixed caps may not.
        if ((gst_caps_is_fixed(caps) || gst_structure_has_field(original, "multiview-mode")) &&
            !mode(original, forward ? input_view : view))
            continue;
        auto *s = gst_structure_copy(original);
        // Packed 4:2:2 is a mono input only. Never offer it to an NV12 consumer.
        if (forward) {
            const char *fmt = gst_structure_get_string(s, "format");
            if (fmt && strcmp(fmt, "NV12") && (view != ImageView::Main || strcmp(fmt, "YUY2"))) {
                gst_structure_free(s);
                continue;
            }
            gst_structure_set(s, "format", G_TYPE_STRING, "NV12", nullptr);
        } else if (view == ImageView::Main) {
            gst_structure_remove_field(s, "format");
        }
        bool valid = true;
        for (const char *name : {"width", "height"}) {
            gint value = 0;
            const guint factor = !strcmp(name, "width") ? width_factor : self->divisor;
            if (gst_structure_get_int(s, name, &value)) {
                if (value <= 0 ||
                    (forward ? guint(value) % factor != 0 : guint(value) > 8128 / factor)) {
                    valid = false;
                    break;
                }
                gst_structure_set(s, name, G_TYPE_INT,
                                  forward ? value / gint(factor) : value * gint(factor), nullptr);
            } else
                gst_structure_remove_field(s, name);
        }
        if (!valid) {
            gst_structure_free(s);
            continue;
        }
        set_mode(s, forward ? view : input_view);
        gst_caps_append_structure_full(result, s,
                                       gst_caps_features_copy(gst_caps_get_features(caps, i)));
    }
    auto *templ = gst_static_pad_template_get_caps(forward ? &src_template : &sink_template);
    auto *bounded = gst_caps_intersect_full(result, templ, GST_CAPS_INTERSECT_FIRST);
    gst_caps_unref(result);
    gst_caps_unref(templ);
    result = bounded;
    if (filter) {
        bounded = gst_caps_intersect_full(filter, result, GST_CAPS_INTERSECT_FIRST);
        gst_caps_unref(result);
        result = bounded;
    }
    return result;
}
static gboolean set_caps(GstBaseTransform *base, GstCaps *in, GstCaps *out)
{
    auto *s = reinterpret_cast<RkRobotScale *>(base);
    GstVideoInfo input{}, output{};
    Geometry g{};
    const auto view = image_view(s->view);
    if (!gst_video_info_from_caps(&input, in) || !gst_video_info_from_caps(&output, out) ||
        !mode(gst_caps_get_structure(in, 0), view == ImageView::Main ? view : ImageView::Stereo) ||
        !mode(gst_caps_get_structure(out, 0), view) ||
        GST_VIDEO_INFO_MULTIVIEW_FLAGS(&input) != GST_VIDEO_MULTIVIEW_FLAGS_NONE ||
        GST_VIDEO_INFO_MULTIVIEW_FLAGS(&output) != GST_VIDEO_MULTIVIEW_FLAGS_NONE ||
        !geometry(input.width, input.height, view, s->divisor, g) ||
        (input.finfo->format != GST_VIDEO_FORMAT_NV12 &&
         (view != ImageView::Main || input.finfo->format != GST_VIDEO_FORMAT_YUY2)) ||
        output.finfo->format != GST_VIDEO_FORMAT_NV12 || output.width != gint(g.output_width) ||
        output.height != gint(g.output_height) ||
        input.interlace_mode != GST_VIDEO_INTERLACE_MODE_PROGRESSIVE ||
        output.interlace_mode != GST_VIDEO_INTERLACE_MODE_PROGRESSIVE)
        return FALSE;
    delete s->native;
    s->native = nullptr;
    s->input = input;
    s->geometry = g;
    return TRUE;
}
static gboolean unit_size(GstBaseTransform *, GstCaps *caps, gsize *size)
{
    GstVideoInfo info{};
    if (!gst_video_info_from_caps(&info, caps))
        return FALSE;
    *size = info.size;
    return TRUE;
}
static gboolean stop(GstBaseTransform *base)
{
    auto *s = reinterpret_cast<RkRobotScale *>(base);
    delete s->native;
    s->native = nullptr;
    return TRUE;
}
static gboolean sink_event(GstBaseTransform *base, GstEvent *event)
{
    if (GST_EVENT_TYPE(event) == GST_EVENT_FLUSH_STOP)
        stop(base);
    return GST_BASE_TRANSFORM_CLASS(rk_robot_scale_parent_class)->sink_event(base, event);
}
static gboolean propose_allocation(GstBaseTransform *, GstQuery *, GstQuery *query)
{
    if (!gst_query_find_allocation_meta(query, GST_VIDEO_META_API_TYPE, nullptr))
        gst_query_add_allocation_meta(query, GST_VIDEO_META_API_TYPE, nullptr);
    // A synchronous conversion returns its capture slot before dispatch.
    // Keep reader headroom in the destination pool only.
    GstCaps *caps = nullptr;
    gst_query_parse_allocation(query, &caps, nullptr);
    if (caps && gst_caps_is_fixed(caps) && !gst_query_get_n_allocation_pools(query) &&
        !g_strcmp0(gst_structure_get_string(gst_caps_get_structure(caps, 0), "format"), "YUY2"))
        gst_query_add_allocation_pool(query, nullptr, 0, 2, 0);
    return TRUE;
}
static gboolean decide_allocation(GstBaseTransform *base, GstQuery *query)
{
    auto *self = reinterpret_cast<RkRobotScale *>(base);
    // UnixFD offers shared memory, not a hardware output pool. For UVC
    // conversion, put the RGA destination directly in the publication pool.
    const bool local = GST_VIDEO_INFO_FORMAT(&self->input) == GST_VIDEO_FORMAT_YUY2 &&
                       !gst_query_get_n_allocation_pools(query);
    const guint count = local ? 6 : 4;
    if (local) {
        GstCaps *out = nullptr;
        gst_query_parse_allocation(query, &out, nullptr);
        GstVideoInfo info{};
        if (!out || !gst_video_info_from_caps(&info, out))
            return FALSE;
        g_autoptr(GstAllocator) allocator =
            GST_ALLOCATOR(g_object_new(camio_heap_get_type(), nullptr));
        if (gst_query_get_n_allocation_params(query))
            gst_query_set_nth_allocation_param(query, 0, allocator, nullptr);
        else
            gst_query_add_allocation_param(query, allocator, nullptr);
        g_autoptr(GstBufferPool) pool = gst_video_buffer_pool_new();
        gst_query_add_allocation_pool(query, pool, info.size, count, count);
    }
    if (!GST_BASE_TRANSFORM_CLASS(rk_robot_scale_parent_class)->decide_allocation(base, query) ||
        !gst_query_get_n_allocation_pools(query))
        return FALSE;
    GstBufferPool *pool = nullptr;
    guint size = 0, low = 0, high = 0;
    GstCaps *caps = nullptr;
    gst_query_parse_allocation(query, &caps, nullptr);
    gst_query_parse_nth_allocation_pool(query, 0, &pool, &size, &low, &high);
    if (!pool || low > count || (high && high < count)) {
        if (pool)
            gst_object_unref(pool);
        return FALSE;
    }
    auto *config = gst_buffer_pool_get_config(pool);
    gst_buffer_pool_config_set_params(config, caps, size, count, count);
    gst_buffer_pool_config_add_option(config, GST_BUFFER_POOL_OPTION_VIDEO_META);
    const bool ok = gst_buffer_pool_set_config(pool, config);
    if (ok)
        gst_query_set_nth_allocation_pool(query, 0, pool, size, count, count);
    gst_object_unref(pool);
    return ok;
}
static gboolean transform_meta(GstBaseTransform *, GstBuffer *, GstMeta *meta, GstBuffer *)
{
    // Exposure and IMU describe the capture, including when only one eye is selected.
    // The downstream pool supplies the new geometry and owns the output pixels.
    return meta->info == rkrobot_camera_frame_meta_register() ||
           meta->info == rkrobot_sensor_frame_meta_register();
}
static GstFlowReturn transform(GstBaseTransform *base, GstBuffer *in, GstBuffer *out)
{
    auto *s = reinterpret_cast<RkRobotScale *>(base);
    ScaleLayout layout{};
    if (!scale_layout(in, out, s->input, s->geometry, layout)) {
        GST_ELEMENT_ERROR(base, STREAM, FORMAT,
                          ("RGA requires linear NV12 or packed YUY2 DMA-BUF input and NV12 output"),
                          (nullptr));
        return GST_FLOW_ERROR;
    }
    try {
        if (!s->native)
            s->native = new NativeRga;
        s->native->scale(layout);
    } catch (const std::exception &e) {
        GST_ELEMENT_ERROR(base, RESOURCE, FAILED, ("RGA scale failed"), ("%s", e.what()));
        return GST_FLOW_ERROR;
    }
    return GST_FLOW_OK;
}
static void set_property(GObject *object, guint property, const GValue *value, GParamSpec *spec)
{
    auto *s = reinterpret_cast<RkRobotScale *>(object);
    GST_OBJECT_LOCK(s);
    if (GST_STATE(s) > GST_STATE_READY || GST_STATE_PENDING(s) > GST_STATE_READY) {
        GST_OBJECT_UNLOCK(s);
        GST_WARNING_OBJECT(s, "view and scale-divisor require READY or NULL");
        return;
    }
    switch (property) {
    case PROP_VIEW:
        g_free(s->view);
        s->view = g_value_dup_string(value);
        break;
    case PROP_DIVISOR:
        s->divisor = g_value_get_uint(value);
        break;
    default:
        GST_OBJECT_UNLOCK(s);
        G_OBJECT_WARN_INVALID_PROPERTY_ID(object, property, spec);
        return;
    }
    GST_OBJECT_UNLOCK(s);
    gst_base_transform_reconfigure_src(GST_BASE_TRANSFORM(s));
}
static void get_property(GObject *object, guint property, GValue *value, GParamSpec *spec)
{
    auto *s = reinterpret_cast<RkRobotScale *>(object);
    switch (property) {
    case PROP_VIEW:
        g_value_set_string(value, s->view);
        break;
    case PROP_DIVISOR:
        g_value_set_uint(value, s->divisor);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID(object, property, spec);
    }
}
static void finalize(GObject *object)
{
    auto *s = reinterpret_cast<RkRobotScale *>(object);
    delete s->native;
    g_free(s->view);
    G_OBJECT_CLASS(rk_robot_scale_parent_class)->finalize(object);
}
static void rk_robot_scale_class_init(RkRobotScaleClass *klass)
{
    auto *object = G_OBJECT_CLASS(klass);
    object->set_property = set_property;
    object->get_property = get_property;
    object->finalize = finalize;
    const auto flags =
        GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS | GST_PARAM_MUTABLE_READY);
    g_object_class_install_property(
        object, PROP_VIEW,
        g_param_spec_string("view", "View",
                            "main for mono; left/right/stereo for declared side-by-side", "main",
                            flags));
    g_object_class_install_property(
        object, PROP_DIVISOR,
        g_param_spec_uint("scale-divisor", "Scale divisor",
                          "Power of two, 1..8, subject to output alignment", 1, 8, 2, flags));
    auto *element = GST_ELEMENT_CLASS(klass);
    gst_element_class_set_static_metadata(
        element, "Rockchip YUY2 conversion and NV12 view scaling", "Filter/Video",
        "Native ROI scaling into downstream DMA-BUF allocation", "RK Robot SDK");
    gst_element_class_add_static_pad_template(element, &sink_template);
    gst_element_class_add_static_pad_template(element, &src_template);
    auto *base = GST_BASE_TRANSFORM_CLASS(klass);
    base->transform_caps = transform_caps;
    base->set_caps = set_caps;
    base->get_unit_size = unit_size;
    base->propose_allocation = propose_allocation;
    base->decide_allocation = decide_allocation;
    base->transform = transform;
    base->transform_meta = transform_meta;
    base->stop = stop;
    base->sink_event = sink_event;
}
static void rk_robot_scale_init(RkRobotScale *self)
{
    gst_video_info_init(&self->input);
    self->native = nullptr;
    self->geometry = {};
    self->view = g_strdup("main");
    self->divisor = 2;
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), FALSE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
}
static gboolean plugin_init(GstPlugin *plugin)
{
    return gst_element_register(plugin, "rkrobotrgascale", GST_RANK_NONE,
                                rk_robot_scale_get_type());
}
#ifndef PACKAGE
#define PACKAGE "rkrobot-camera-rga"
#endif
GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, rkrobotrga,
                  "Explicit Rockchip NV12 hardware scaling", plugin_init, "0.1", "GPL",
                  "CamIO", "https://github.com/horizon105457/camio")
