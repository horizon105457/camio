// CSI ownership is contained in this native bin; no daemon, frame copy or worker loop.
#include "controls.hpp"
#include "devices.hpp"
#include <rkrobot/source-interface.h>
#include <rkrobot/video-layout.h>
#include <gst/gst.h>
#include <gst/video/video.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <cmath>
#include <memory>
#include <set>
#include <string>

namespace
{
struct State {
    camera::Config options, selected;
    camera::Controls controls{selected};
    std::unique_ptr<camera::AiqBackend> pending;
    GstElement *capture = nullptr, *filter = nullptr;
    std::string identity;
    bool running = false;
};
} // namespace
typedef struct _RkrobotCsiSrc {
    GstBin parent;
    State *state;
} RkrobotCsiSrc;
typedef struct _RkrobotCsiSrcClass {
    GstBinClass parent;
} RkrobotCsiSrcClass;
static void source_interface_init(RkrobotCameraSourceInterface *iface);
G_DEFINE_TYPE_WITH_CODE(RkrobotCsiSrc, rkrobot_csi_src, GST_TYPE_BIN,
                        G_IMPLEMENT_INTERFACE(RKROBOT_TYPE_CAMERA_SOURCE, source_interface_init))

namespace
{
enum Property {
    PROP_ZERO,
    PROP_SENSOR,
    PROP_CAPTURE,
    PROP_BUS,
    PROP_DEVICE,
    PROP_BACKEND,
    PROP_IQ_DIRECTORY,
    PROP_IQ_FILE,
    PROP_WIDTH,
    PROP_HEIGHT,
    PROP_FPS_N,
    PROP_FPS_D,
    PROP_SENSOR_WIDTH,
    PROP_SENSOR_HEIGHT,
    PROP_CAPTURE_BUFFERS
};
const char *const property_names[] = {
    "sensor-entity", "capture-entity", "media-bus-info", "device",          "backend",
    "iq-directory",  "iq-file",        "width",          "height",          "fps-n",
    "fps-d",         "sensor-width",   "sensor-height",  "capture-buffers", nullptr};
const char *const views[] = {"main", nullptr};
RkrobotCameraInitialControl initial_controls[6]{};
const RkrobotCameraSourceInfo info{"video-v1", views, property_names, initial_controls};
State &state(RkrobotCameraSource *source)
{
    return *reinterpret_cast<RkrobotCsiSrc *>(source)->state;
}
void error(GError **output, const std::exception &e)
{
    auto code = RKROBOT_CAMERA_SOURCE_BACKEND_FAILURE;
    const auto *control = dynamic_cast<const camera::ControlError *>(&e);
    if (control) {
        if (control->partial || control->name == "PartialApply")
            code = RKROBOT_CAMERA_SOURCE_PARTIAL_APPLY;
        else if (control->name == "NotSupported")
            code = RKROBOT_CAMERA_SOURCE_UNSUPPORTED;
        else if (control->name == "InvalidArgument")
            code = RKROBOT_CAMERA_SOURCE_INVALID_ARGUMENT;
        else if (control->name == "OutOfRange")
            code = RKROBOT_CAMERA_SOURCE_OUT_OF_RANGE;
    }
    g_set_error_literal(output, RKROBOT_CAMERA_SOURCE_ERROR, code, e.what());
}
void configured(const camera::Config &c)
{
    if (!c.width || !c.height || !c.fps_n || !c.fps_d || c.width % 2 || c.height % 2)
        throw camera::ControlError(
            "InvalidArgument", "CSI requires even width/height and a positive rational frame rate");
    if (!!c.sensor_width != !!c.sensor_height)
        throw camera::ControlError("InvalidArgument",
                                   "sensor-width and sensor-height must be provided together");
}
void resolve(State &s)
{
    configured(s.options);
    s.selected = s.options;
    auto device = camera::select_capture_device(s.selected, s.pending);
    struct stat status {
    };
    if (stat(device.c_str(), &status) || !S_ISCHR(status.st_mode))
        throw camera::ControlError("BackendFailure",
                                   "resolved CSI capture node is not a character device");
    s.identity = "v4l2:" + std::to_string(major(status.st_rdev)) + ":" +
                 std::to_string(minor(status.st_rdev));
}
const RkrobotCameraSourceInfo *get_info(RkrobotCameraSource *) { return &info; }
gchar *source_resolve(RkrobotCameraSource *source, GError **output)
{
    try {
        auto &s = state(source);
        if (s.identity.empty())
            resolve(s);
        return g_strdup(s.identity.c_str());
    } catch (const std::exception &e) {
        error(output, e);
        return nullptr;
    }
}
GVariant *control_capabilities(RkrobotCameraSource *source, GError **output)
{
    try {
        return g_variant_ref_sink(state(source).controls.capabilities());
    } catch (const std::exception &e) {
        error(output, e);
        return nullptr;
    }
}
GVariant *read_control(RkrobotCameraSource *source, gboolean wb,
                       GError **output)
{
    try {
        return g_variant_ref_sink(state(source).controls.state(wb));
    } catch (const std::exception &e) {
        error(output, e);
        return nullptr;
    }
}
gboolean write_control(RkrobotCameraSource *source, GVariant *request, gboolean wb, GError **output)
{
    try {
        state(source).controls.set(request, wb);
        return TRUE;
    } catch (const std::exception &e) {
        error(output, e);
        return FALSE;
    }
}
using Variant = std::unique_ptr<GVariant, decltype(&g_variant_unref)>;
Variant request(GVariant *initial, bool wb)
{
    const char *mode_key = wb ? "white_balance_mode" : "exposure_mode";
    const char *value_key = wb ? "white_balance_temperature_kelvin" : "exposure_time_us";
    Variant mode_value(g_variant_lookup_value(initial, mode_key, nullptr), g_variant_unref);
    Variant primary(g_variant_lookup_value(initial, value_key, nullptr), g_variant_unref);
    Variant gain(wb ? nullptr : g_variant_lookup_value(initial, "exposure_gain", nullptr),
                 g_variant_unref);
    if (!mode_value && !primary && !gain)
        return {nullptr, g_variant_unref};
    // Explicit complete groups are smaller and safer than guessing current AE state.
    const char *mode = mode_value && g_variant_is_of_type(mode_value.get(), G_VARIANT_TYPE_STRING)
                           ? g_variant_get_string(mode_value.get(), nullptr)
                           : nullptr;
    if (!mode || (!g_str_equal(mode, "auto") && !g_str_equal(mode, "manual")))
        throw camera::ControlError("InvalidArgument",
                                   "startup control group requires explicit auto/manual mode");
    bool manual = g_str_equal(mode, "manual");
    if ((!manual && (primary || gain)) || (manual && (!primary || (!wb && !gain))))
        throw camera::ControlError(
            "InvalidArgument",
            "manual startup group requires all values; auto mode accepts no values");
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    g_variant_builder_add(&b, "{sv}", "mode", g_variant_new_string(mode));
    if (manual) {
        if (wb) {
            if (!g_variant_is_of_type(primary.get(), G_VARIANT_TYPE_UINT32)) {
                g_variant_builder_clear(&b);
                throw camera::ControlError(
                    "InvalidArgument", "white balance startup temperature requires uint32 kelvin");
            }
            g_variant_builder_add(&b, "{sv}", "temperature_kelvin", primary.get());
        } else {
            if (!g_variant_is_of_type(primary.get(), G_VARIANT_TYPE_DOUBLE) ||
                !g_variant_is_of_type(gain.get(), G_VARIANT_TYPE_DOUBLE) ||
                !std::isfinite(g_variant_get_double(primary.get())) ||
                !std::isfinite(g_variant_get_double(gain.get()))) {
                g_variant_builder_clear(&b);
                throw camera::ControlError("InvalidArgument",
                                           "startup exposure requires finite double time_us/gain");
            }
            g_variant_builder_add(&b, "{sv}", "time_us", primary.get());
            g_variant_builder_add(&b, "{sv}", "gain", gain.get());
        }
    }
    return {g_variant_ref_sink(g_variant_builder_end(&b)), g_variant_unref};
}
gboolean initialize(RkrobotCameraSource *source, GVariant *initial, GError **output)
{
    bool applied = false;
    try {
        if (!initial || !g_variant_is_of_type(initial, G_VARIANT_TYPE_VARDICT))
            throw camera::ControlError("InvalidArgument", "initial controls must be a dictionary");
        std::set<std::string> seen;
        GVariantIter iter;
        const gchar *key;
        GVariant *value;
        g_variant_iter_init(&iter, initial);
        while (g_variant_iter_next(&iter, "{&sv}", &key, &value)) {
            g_variant_unref(value);
            bool known = false;
            for (auto *spec = initial_controls; spec->name; ++spec)
                known |= g_str_equal(key, spec->name);
            if (!known || !seen.insert(key).second)
                throw camera::ControlError("InvalidArgument",
                                           "unknown or duplicate startup control");
        }
        auto exposure = request(initial, false), wb = request(initial, true);
        for (bool white_balance : {false, true}) {
            auto *value_request = (white_balance ? wb : exposure).get();
            if (value_request) {
                state(source).controls.set(value_request, white_balance);
                applied = true;
            }
        }
        return TRUE;
    } catch (const std::exception &e) {
        if (applied)
            g_set_error_literal(output, RKROBOT_CAMERA_SOURCE_ERROR,
                                RKROBOT_CAMERA_SOURCE_PARTIAL_APPLY, e.what());
        else
            error(output, e);
        return FALSE;
    }
}
GstPadProbeReturn allocation(GstPad *, GstPadProbeInfo *probe, gpointer data)
{
    auto &s = *static_cast<State *>(data);
    auto *query = GST_PAD_PROBE_INFO_QUERY(probe);
    // Keep downstream pool and layout declarations intact. Offer our hint
    // once, when a successful allocation query returns without a pool.
    if (GST_QUERY_TYPE(query) == GST_QUERY_ALLOCATION && !gst_query_get_n_allocation_pools(query))
        gst_query_add_allocation_pool(query, nullptr, 0, s.options.capture_buffers, 0);
    return GST_PAD_PROBE_OK;
}
GstPadProbeReturn frame(GstPad *pad, GstPadProbeInfo *probe, gpointer data)
{
    auto *self = static_cast<RkrobotCsiSrc *>(data);
    auto &s = *self->state;
    auto *buffer = GST_PAD_PROBE_INFO_BUFFER(probe);
    if (!buffer)
        return GST_PAD_PROBE_OK;
    GstCaps *caps = gst_pad_get_current_caps(pad);
    GstVideoInfo video;
    const gchar *reason = nullptr;
    bool valid = rkrobot_camera_nv12_layout_check(buffer, caps, TRUE, &video, &reason);
    if (caps)
        gst_caps_unref(caps);
    if (valid)
        valid = GST_VIDEO_INFO_WIDTH(&video) == static_cast<int>(s.selected.width) &&
                GST_VIDEO_INFO_HEIGHT(&video) == static_cast<int>(s.selected.height) &&
                guint64(GST_VIDEO_INFO_FPS_N(&video)) * s.selected.fps_d ==
                    guint64(GST_VIDEO_INFO_FPS_D(&video)) * s.selected.fps_n;
    if (!valid) {
        GST_ELEMENT_ERROR(self, STREAM, FORMAT,
                          ("CSI output does not satisfy configured NV12 DMA-BUF layout"),
                          ("%s", reason ? reason : "negotiated dimensions/frame rate differ"));
        return GST_PAD_PROBE_DROP;
    }
    return GST_PAD_PROBE_OK;
}
void set_property(GObject *object, guint property, const GValue *value, GParamSpec *spec)
{
    auto *self = reinterpret_cast<RkrobotCsiSrc *>(object);
    auto &s = *self->state;
    if (GST_STATE(self) != GST_STATE_NULL) {
        GST_WARNING_OBJECT(self, "source properties require NULL state");
        return;
    }
    auto &c = s.options;
    switch (property) {
    case PROP_SENSOR:
        c.sensor_entity = g_value_get_string(value) ? g_value_get_string(value) : "";
        break;
    case PROP_CAPTURE:
        c.capture_entity = g_value_get_string(value) ? g_value_get_string(value) : "";
        break;
    case PROP_BUS:
        c.media_bus_info = g_value_get_string(value) ? g_value_get_string(value) : "";
        break;
    case PROP_DEVICE:
        c.device = g_value_get_string(value) ? g_value_get_string(value) : "";
        break;
    case PROP_BACKEND:
        c.aiq_backend = g_value_get_string(value) ? g_value_get_string(value) : "";
        break;
    case PROP_IQ_DIRECTORY:
        c.iq_directory = g_value_get_string(value) ? g_value_get_string(value) : "";
        break;
    case PROP_IQ_FILE:
        c.iq_file = g_value_get_string(value) ? g_value_get_string(value) : "";
        break;
    case PROP_WIDTH:
        c.width = g_value_get_uint(value);
        break;
    case PROP_HEIGHT:
        c.height = g_value_get_uint(value);
        break;
    case PROP_FPS_N:
        c.fps_n = g_value_get_uint(value);
        break;
    case PROP_FPS_D:
        c.fps_d = g_value_get_uint(value);
        break;
    case PROP_SENSOR_WIDTH:
        c.sensor_width = g_value_get_uint(value);
        break;
    case PROP_SENSOR_HEIGHT:
        c.sensor_height = g_value_get_uint(value);
        break;
    case PROP_CAPTURE_BUFFERS:
        c.capture_buffers = g_value_get_uint(value);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID(object, property, spec);
        return;
    }
    s.identity.clear();
    s.pending.reset();
}
void get_property(GObject *object, guint property, GValue *value, GParamSpec *spec)
{
    auto &c = reinterpret_cast<RkrobotCsiSrc *>(object)->state->options;
    switch (property) {
    case PROP_SENSOR:
        g_value_set_string(value, c.sensor_entity.c_str());
        break;
    case PROP_CAPTURE:
        g_value_set_string(value, c.capture_entity.c_str());
        break;
    case PROP_BUS:
        g_value_set_string(value, c.media_bus_info.c_str());
        break;
    case PROP_DEVICE:
        g_value_set_string(value, c.device.c_str());
        break;
    case PROP_BACKEND:
        g_value_set_string(value, c.aiq_backend.c_str());
        break;
    case PROP_IQ_DIRECTORY:
        g_value_set_string(value, c.iq_directory.c_str());
        break;
    case PROP_IQ_FILE:
        g_value_set_string(value, c.iq_file.c_str());
        break;
    case PROP_WIDTH:
        g_value_set_uint(value, c.width);
        break;
    case PROP_HEIGHT:
        g_value_set_uint(value, c.height);
        break;
    case PROP_FPS_N:
        g_value_set_uint(value, c.fps_n);
        break;
    case PROP_FPS_D:
        g_value_set_uint(value, c.fps_d);
        break;
    case PROP_SENSOR_WIDTH:
        g_value_set_uint(value, c.sensor_width);
        break;
    case PROP_SENSOR_HEIGHT:
        g_value_set_uint(value, c.sensor_height);
        break;
    case PROP_CAPTURE_BUFFERS:
        g_value_set_uint(value, c.capture_buffers);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID(object, property, spec);
    }
}
GstStateChangeReturn change_state(GstElement *element, GstStateChange transition)
{
    auto *self = reinterpret_cast<RkrobotCsiSrc *>(element);
    auto &s = *self->state;
    bool started = false;
    try {
        if (transition == GST_STATE_CHANGE_NULL_TO_READY) {
            if (!s.capture || !s.filter)
                throw std::runtime_error("native v4l2src/capsfilter unavailable");
            if (s.identity.empty())
                resolve(s);
            g_object_set(s.capture, "device", s.selected.device.c_str(), nullptr);
            gst_util_set_object_arg(G_OBJECT(s.capture), "io-mode", "dmabuf");
            GstCaps *caps = gst_caps_new_simple(
                "video/x-raw", "format", G_TYPE_STRING, "NV12", "width", G_TYPE_INT,
                s.selected.width, "height", G_TYPE_INT, s.selected.height, "framerate",
                GST_TYPE_FRACTION, s.selected.fps_n, s.selected.fps_d, nullptr);
            g_object_set(s.filter, "caps", caps, nullptr);
            gst_caps_unref(caps);
            if (!s.pending)
                resolve(s);
            s.controls.start(std::move(s.pending));
            s.running = started = true;
        }
        auto result =
            GST_ELEMENT_CLASS(rkrobot_csi_src_parent_class)->change_state(element, transition);
        if ((result == GST_STATE_CHANGE_FAILURE && started) ||
            transition == GST_STATE_CHANGE_READY_TO_NULL) {
            s.controls.stop();
            s.running = false;
        }
        if (transition == GST_STATE_CHANGE_READY_TO_NULL) {
            s.pending.reset();
            s.identity.clear();
        }
        return result;
    } catch (const std::exception &e) {
        if (started || s.running) {
            s.controls.stop();
            s.running = false;
        }
        GST_ELEMENT_ERROR(self, RESOURCE, FAILED, ("%s", e.what()),
                          ("CSI source state transition failed"));
        return GST_STATE_CHANGE_FAILURE;
    }
}
void finalize(GObject *object)
{
    auto *self = reinterpret_cast<RkrobotCsiSrc *>(object);
    delete self->state;
    self->state = nullptr;
    G_OBJECT_CLASS(rkrobot_csi_src_parent_class)->finalize(object);
}
GType control_mode_type()
{
    static gsize type = 0;
    if (g_once_init_enter(&type)) {
        static const GEnumValue values[] = {
            {0, "Automatic", "auto"}, {1, "Manual", "manual"}, {0, nullptr, nullptr}};
        GType registered = g_enum_register_static("RkrobotCsiControlMode", values);
        g_once_init_leave(&type, registered);
    }
    return static_cast<GType>(type);
}
} // namespace
static void source_interface_init(RkrobotCameraSourceInterface *iface)
{
    iface->get_info = get_info;
    iface->resolve = source_resolve;
    iface->control_capabilities = control_capabilities;
    iface->read_control = read_control;
    iface->write_control = write_control;
    iface->initialize = initialize;
}
static void rkrobot_csi_src_init(RkrobotCsiSrc *self)
{
    self->state = new State;
    auto &s = *self->state;
    s.options.capture_buffers = 30;
    s.capture = gst_element_factory_make("v4l2src", "capture");
    s.filter = gst_element_factory_make("capsfilter", "output");
    if (!s.capture || !s.filter) {
        if (s.capture)
            gst_object_unref(s.capture);
        if (s.filter)
            gst_object_unref(s.filter);
        s.capture = s.filter = nullptr;
        return;
    }
    gst_bin_add_many(GST_BIN(self), s.capture, s.filter, nullptr);
    if (!gst_element_link(s.capture, s.filter))
        return;
    GstPad *pad = gst_element_get_static_pad(s.filter, "src");
    gst_pad_add_probe(
        pad,
        static_cast<GstPadProbeType>(GST_PAD_PROBE_TYPE_QUERY_DOWNSTREAM | GST_PAD_PROBE_TYPE_PULL),
        allocation, &s, nullptr);
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, frame, self, nullptr);
    GstPad *ghost = gst_ghost_pad_new("src", pad);
    gst_object_unref(pad);
    gst_element_add_pad(GST_ELEMENT(self), ghost);
}
static void rkrobot_csi_src_class_init(RkrobotCsiSrcClass *klass)
{
    auto *object = G_OBJECT_CLASS(klass);
    auto *element = GST_ELEMENT_CLASS(klass);
    object->set_property = set_property;
    object->get_property = get_property;
    object->finalize = finalize;
    element->change_state = change_state;
    gst_element_class_set_static_metadata(element, "RKRobot CSI camera source", "Source/Video",
                                          "Native CSI/RKAIQ ownership with DMA-BUF output",
                                          "RKRobot");
    GstCaps *caps = gst_caps_from_string("video/x-raw,format=NV12");
    GstPadTemplate *pad = gst_pad_template_new("src", GST_PAD_SRC, GST_PAD_ALWAYS, caps);
    gst_element_class_add_pad_template(element, pad);
    gst_caps_unref(caps);
    const auto flags = static_cast<GParamFlags>(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);
    const char *strings[] = {"sensor-entity", "capture-entity", "media-bus-info", "device",
                             "backend",       "iq-directory",   "iq-file"};
    for (guint i = 0; i < G_N_ELEMENTS(strings); ++i)
        g_object_class_install_property(object, PROP_SENSOR + i,
                                        g_param_spec_string(strings[i], strings[i],
                                                            "CSI selector/platform option",
                                                            i == 4 ? "auto" : "", flags));
    const char *numbers[] = {"width", "height", "fps-n", "fps-d", "sensor-width", "sensor-height"};
    for (guint i = 0; i < G_N_ELEMENTS(numbers); ++i)
        g_object_class_install_property(object, PROP_WIDTH + i,
                                        g_param_spec_uint(numbers[i], numbers[i],
                                                          "Explicit CSI mode parameter", 0,
                                                          G_MAXINT, 0, flags));
    g_object_class_install_property(
        object, PROP_CAPTURE_BUFFERS,
        g_param_spec_uint("capture-buffers", "Capture buffers",
                          "Native allocation minimum request; verify actual pool size", 2, 32, 30,
                          flags));
    const auto readable = static_cast<GParamFlags>(G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
    initial_controls[0] = {"exposure_mode",
                           g_param_spec_enum("exposure-mode", "Exposure mode", "Startup AE mode",
                                             control_mode_type(), 0, readable)};
    initial_controls[1] = {"exposure_time_us",
                           g_param_spec_double("exposure-time-us", "Exposure time",
                                               "Microseconds; actual range from active platform", 0,
                                               G_MAXDOUBLE, 0, readable)};
    initial_controls[2] = {
        "exposure_gain", g_param_spec_double("exposure-gain", "Exposure gain",
                                             "Linear multiplier; actual range from active platform",
                                             0, G_MAXDOUBLE, 0, readable)};
    initial_controls[3] = {"white_balance_mode",
                           g_param_spec_enum("white-balance-mode", "White balance mode",
                                             "Startup AWB mode", control_mode_type(), 0, readable)};
    initial_controls[4] = {"white_balance_temperature_kelvin",
                           g_param_spec_uint("white-balance-temperature-kelvin",
                                             "Colour temperature",
                                             "Kelvin; actual range from active platform", 1,
                                             G_MAXUINT, 4500, readable)};
    for (auto *entry = initial_controls; entry->name; ++entry)
        g_param_spec_ref_sink(entry->spec);
}
#ifndef PACKAGE
#define PACKAGE "rkrobot-camera-csi"
#endif
static gboolean plugin_init(GstPlugin *plugin)
{
    return gst_element_register(plugin, "rkrobotcsisrc", GST_RANK_NONE, rkrobot_csi_src_get_type());
}
GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, rkrobotcsi, "RKRobot native CSI source",
                  plugin_init, "0.1", "Proprietary", PACKAGE, "rkrobot-camera")
