#include "config.h"
#include "stream-selection.hpp"
#include <rkrobot/source-interface.h>
#include <yaml-cpp/yaml.h>
#include <algorithm>
#include <cmath>
#include <set>
#include <stdexcept>

namespace
{
using std::runtime_error;
using std::string;

void fields(const YAML::Node &map, std::initializer_list<string> allowed)
{
    if (!map.IsMap())
        throw runtime_error("expected a mapping");
    std::set<string> keys;
    for (const auto &item : map) {
        auto key = item.first.as<string>();
        if (!keys.insert(key).second)
            throw runtime_error("duplicate field: " + key);
        if (allowed.size() && std::find(allowed.begin(), allowed.end(), key) == allowed.end())
            throw runtime_error("unsupported field: " + key);
    }
}

string text(const YAML::Node &field)
{
    if (!field.IsScalar() || field.Scalar().empty() || field.Scalar().find('\0') != string::npos)
        throw runtime_error("non-empty string required");
    return field.Scalar();
}

GVariant *initial_controls(GstElement *source, const YAML::Node &map)
{
    fields(map, {});
    if (!map.size())
        return nullptr;
    if (!RKROBOT_IS_CAMERA_SOURCE(source))
        throw runtime_error("source has no startup control interface");
    const auto *info = rkrobot_camera_source_get_info(RKROBOT_CAMERA_SOURCE(source));
    g_autoptr(GVariantBuilder) builder = g_variant_builder_new(G_VARIANT_TYPE_VARDICT);
    for (const auto &item : map) {
        auto key = text(item.first);
        const auto *field = info->initial_controls;
        while (field && field->name && key != field->name)
            ++field;
        if (!field || !field->name)
            throw runtime_error("unknown startup control: " + key);
        auto *spec = field->spec;
        const auto value = text(item.second);
        g_auto(GValue) parsed = G_VALUE_INIT;
        g_value_init(&parsed, G_PARAM_SPEC_VALUE_TYPE(spec));
        if (!gst_value_deserialize(&parsed, value.c_str()) || g_param_value_validate(spec, &parsed))
            throw runtime_error("invalid startup control: " + key);
        GVariant *v;
        if (G_IS_PARAM_SPEC_UINT(spec))
            v = g_variant_new_uint32(g_value_get_uint(&parsed));
        else if (G_IS_PARAM_SPEC_DOUBLE(spec) && std::isfinite(g_value_get_double(&parsed)))
            v = g_variant_new_double(g_value_get_double(&parsed));
        else if (G_IS_PARAM_SPEC_ENUM(spec) &&
                 g_enum_get_value_by_nick(G_PARAM_SPEC_ENUM(spec)->enum_class, value.c_str()))
            v = g_variant_new_string(value.c_str());
        else
            throw runtime_error("unsupported startup control value: " + key);
        g_variant_builder_add(builder, "{sv}", key.c_str(), v);
    }
    return g_variant_ref_sink(g_variant_builder_end(builder));
}

// Only bind the file to this input and output mode. Intrinsics and IMU data
// belong to consumers. A missing site file must not prevent raw capture.
void bind_calibration(const string &path, const char *instance, GstElement *source, CamioConfig *out)
{
    try {
        g_autofree gchar *data = nullptr;
        gsize size;
        if (!g_path_is_absolute(path.c_str()) ||
            !g_file_get_contents(path.c_str(), &data, &size, nullptr))
            throw runtime_error("expected a readable absolute calibration path");
        const auto docs = YAML::LoadAll(string(data, size));
        if (docs.size() != 1)
            throw runtime_error("expected one rig document");
        const auto &rig = docs.front();
        if (text(rig["instance"]) != instance)
            throw runtime_error("wrong instance");
        auto *device = g_object_class_find_property(G_OBJECT_GET_CLASS(source), "device");
        if (device && G_IS_PARAM_SPEC_STRING(device) && (device->flags & G_PARAM_READABLE)) {
            g_autofree gchar *id = nullptr;
            g_object_get(source, "device", &id, nullptr);
            if (!id || strpbrk(id, "*?[") || text(rig["device"]) != id)
                throw runtime_error("expected the same explicit capture device");
        }
        const auto mode = rig["output"].as<std::vector<int>>();
        if (mode.size() != 4 || *std::min_element(mode.begin(), mode.end()) <= 0)
            throw runtime_error("expected output [width, height, fps-n, fps-d]");
        out->calibration_caps = gst_caps_new_simple(
            "video/x-raw", "width", G_TYPE_INT, mode[0], "height", G_TYPE_INT, mode[1],
            "framerate", GST_TYPE_FRACTION, mode[2], mode[3], nullptr);
        out->calibration_sha256 =
            g_compute_checksum_for_data(G_CHECKSUM_SHA256, (const guchar *)data, size);
    } catch (const std::exception &e) {
        g_printerr("CamIO: uncalibrated input: %s\n", e.what());
    }
}

void capture_config(const YAML::Node &cfg, const char *instance, CamioConfig *out)
{
    const auto source = cfg["source"];
    fields(source, {"factory", "properties"});
    auto factory = text(source["factory"]);
    auto spec = factory + " name=source";
    if (source["properties"])
        spec += " " + text(source["properties"]);
    g_autoptr(GError) error = nullptr;
    g_autoptr(GstElement) input =
        gst_parse_launch_full(spec.c_str(), nullptr, GST_PARSE_FLAG_FATAL_ERRORS, &error);
    if (!input || error)
        throw runtime_error(error ? error->message : "missing source");
    if (!gst_element_get_factory(input) ||
        factory != GST_OBJECT_NAME(gst_element_get_factory(input)) ||
        !g_str_equal(GST_OBJECT_NAME(input), "source"))
        throw runtime_error("source must be a single factory with properties");
    if (cfg["calibration"])
        bind_calibration(text(cfg["calibration"]), instance, input, out);
    if (cfg["initial_controls"])
        out->controls = initial_controls(input, cfg["initial_controls"]);

    // The source controls device ownership. Only the middle fragment is configurable.
    auto tail =
        string("capsfilter caps=video/x-raw,format=NV12 ! "
               "rkrobotunixfdsink name=publish sync=false async=false enable-last-sample=false");
    if (cfg["processing"])
        tail = text(cfg["processing"]) + " ! " + tail;
    g_autoptr(GstElement) output = gst_parse_bin_from_description_full(
        tail.c_str(), TRUE, nullptr, GST_PARSE_FLAG_FATAL_ERRORS, &error);
    if (!output || error)
        throw runtime_error(error ? error->message : "invalid processing");
    out->pipeline = gst_pipeline_new(nullptr);
    gst_object_ref_sink(input);
    gst_object_ref_sink(output);
    gst_bin_add_many(GST_BIN(out->pipeline), input, output, nullptr);
    if (!gst_element_link(input, output))
        throw runtime_error("cannot link source to processing");
    if (const auto local = cfg["local"]) {
        fields(local, {"max_inflight"});
        if (local["max_inflight"]) {
            auto limit = local["max_inflight"].as<guint>();
            if (limit < 2)
                throw runtime_error("max_inflight must be at least two");
            g_autoptr(GstElement) sink = gst_bin_get_by_name(GST_BIN(output), "publish");
            g_object_set(sink, "max-inflight", limit, nullptr);
        }
    }
}

void preview_config(const YAML::Node &stream, CamioConfig *out)
{
    fields(stream, {"enabled", "take_every", "port", "mount", "bind_address", "pipeline"});
    if (!stream["enabled"].as<bool>(false))
        throw runtime_error("preview disabled");
    auto port = stream["port"].as<guint>();
    auto mount = text(stream["mount"]);
    out->every = stream["take_every"] ? stream["take_every"].as<guint>() : 1;
    if (!port || port > 65535 || !out->every || mount.front() != '/')
        throw runtime_error("invalid RTSP port, mount or take_every");
    out->port = g_strdup_printf("%u", port);
    out->mount = g_strdup(mount.c_str());
    out->address =
        g_strdup(stream["bind_address"] ? text(stream["bind_address"]).c_str() : "127.0.0.1");
    out->launch = g_strdup_printf("( rkrobotunixfdsrc name=receiver ! %s )",
                                  text(stream["pipeline"]).c_str());
    g_autoptr(GError) error = nullptr;
    g_autoptr(GstElement) bin =
        gst_parse_launch_full(out->launch, nullptr, GST_PARSE_FLAG_FATAL_ERRORS, &error);
    if (!bin || error || !GST_IS_BIN(bin))
        throw runtime_error(error ? error->message : "invalid RTSP pipeline");
    g_autoptr(GstElement) pay = gst_bin_get_by_name(GST_BIN(bin), "pay0");
    if (!pay || !g_object_class_find_property(G_OBJECT_GET_CLASS(pay), "pt"))
        throw runtime_error("expected RTP payloader named pay0");
}
} // namespace

gboolean camio_load(const char *file, const char *instance, gboolean preview, CamioConfig *out)
{
    try {
        if (!file || !instance ||
            !g_regex_match_simple("^[a-zA-Z][a-zA-Z0-9_-]{0,47}\\z", instance,
                                  GRegexCompileFlags(0), GRegexMatchFlags(0)))
            throw runtime_error("expected --config FILE --instance NAME");
        g_autofree gchar *data = nullptr;
        g_autoptr(GError) error = nullptr;
        gsize length;
        if (!g_file_get_contents(file, &data, &length, &error))
            throw runtime_error(error->message);
        const auto docs = YAML::LoadAll(string(data, length));
        if (docs.size() != 1)
            throw runtime_error("expected one YAML document");
        const auto &root = docs.front();
        fields(root, {});
        if (root["config_version"].as<int>() != 3)
            throw runtime_error("expected CamIO config_version 3");
        const auto cfg = root[instance];
        fields(cfg, {"enabled", "source", "initial_controls", "calibration", "processing", "local", "stream"});
        if (!cfg["enabled"].as<bool>(false))
            throw runtime_error("instance disabled");
        out->revision =
            g_compute_checksum_for_data(G_CHECKSUM_SHA256, (const guchar *)data, length);
        out->socket = g_strdup_printf("/run/camio/%s/video.sock", instance);
        if (preview)
            preview_config(cfg["stream"], out);
        else
            capture_config(cfg, instance, out);
        return TRUE;
    } catch (const std::exception &e) {
        g_printerr("CamIO: %s\n", e.what());
        return FALSE;
    }
}

void camio_config_clear(CamioConfig *cfg)
{
    gst_clear_object(&cfg->pipeline);
    g_clear_pointer(&cfg->controls, g_variant_unref);
    g_free(cfg->socket);
    g_free(cfg->revision);
    g_free(cfg->calibration_sha256);
    gst_clear_caps(&cfg->calibration_caps);
    g_free(cfg->launch);
    g_free(cfg->address);
    g_free(cfg->port);
    g_free(cfg->mount);
}

void camio_select_frames(GstElement *receiver, guint every)
{
    if (every <= 1)
        return;
    g_autoptr(GstPad) pad = gst_element_get_static_pad(receiver, "src");
    gst_pad_add_probe(
        pad, GstPadProbeType(GST_PAD_PROBE_TYPE_BUFFER | GST_PAD_PROBE_TYPE_EVENT_DOWNSTREAM),
        camera::StreamSelection::probe, new camera::StreamSelection(every),
        [](gpointer s) { delete static_cast<camera::StreamSelection *>(s); });
}
