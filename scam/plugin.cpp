#include "parser.hpp"
#include <rkrobot/source-interface.h>
#include <gst/allocators/gstdmabuf.h>
#include <gst/base/gstbasetransform.h>
#include <gst/video/video.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <fcntl.h>
#include <glob.h>
#include <unistd.h>
#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

// The only transform is metadata parsing and a memory view: no pixel conversion,
// application bridge, extra queue, source timestamp rewrite or private frame pool.
struct ScamView {
    GstBaseTransform parent;
    scam::Parser *parser;
    guint received;
};
struct ScamViewClass {
    GstBaseTransformClass parent;
};
G_DEFINE_TYPE(ScamView, scam_view, GST_TYPE_BASE_TRANSFORM)
static GstStaticPadTemplate view_sink = GST_STATIC_PAD_TEMPLATE(
    "sink", GST_PAD_SINK, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw,format=NV12,width=4000,height=1200,framerate=30/1"));
static GstStaticPadTemplate view_src = GST_STATIC_PAD_TEMPLATE(
    "src", GST_PAD_SRC, GST_PAD_ALWAYS,
    GST_STATIC_CAPS("video/x-raw,format=NV12,width=3840,height=1200,framerate=30/"
                    "1,multiview-mode=side-by-side,views=2"));
static GstCaps *view_caps(GstBaseTransform *, GstPadDirection direction, GstCaps *caps,
                          GstCaps *filter)
{
    GstCaps *result = gst_caps_copy(caps);
    for (guint i = 0; i < gst_caps_get_size(result); ++i) {
        auto *s = gst_caps_get_structure(result, i);
        gst_structure_set(s, "width", G_TYPE_INT, direction == GST_PAD_SINK ? 3840 : 4000, NULL);
        if (direction == GST_PAD_SINK)
            gst_structure_set(s, "multiview-mode", G_TYPE_STRING, "side-by-side", "views",
                              G_TYPE_INT, 2, NULL);
        else
            gst_structure_remove_fields(s, "multiview-mode", "views", "multiview-flags", NULL);
    }
    auto *templ =
        gst_static_pad_template_get_caps(direction == GST_PAD_SINK ? &view_src : &view_sink);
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
static gboolean view_set_caps(GstBaseTransform *, GstCaps *input, GstCaps *output)
{
    GstVideoInfo in{}, out{};
    return gst_video_info_from_caps(&in, input) && gst_video_info_from_caps(&out, output) &&
           in.width == 4000 && in.height == 1200 && out.width == 3840 && out.height == 1200 &&
           in.finfo->format == GST_VIDEO_FORMAT_NV12 &&
           out.finfo->format == GST_VIDEO_FORMAT_NV12 && in.fps_n == 30 && in.fps_d == 1 &&
           out.fps_n == 30 && out.fps_d == 1;
}
static GstVideoMeta *layout(GstBuffer *input, gsize &required)
{
    auto *m = gst_buffer_get_video_meta(input);
    if (!m || m->format != GST_VIDEO_FORMAT_NV12 || m->width != 4000 || m->height != 1200 ||
        m->n_planes != 2 || m->stride[0] < 4000 || m->stride[1] < 4000 ||
        gst_buffer_n_memory(input) != 1 || !gst_is_dmabuf_memory(gst_buffer_peek_memory(input, 0)))
        return nullptr;
    const gsize bytes = gst_buffer_get_size(input);
    gsize visible_end[2];
    required = 0;
    for (guint plane = 0; plane < 2; ++plane) {
        const gsize rows = plane ? 600 : 1200;
        if (m->offset[plane] > bytes || gsize(m->stride[plane]) > (G_MAXSIZE - 4000) / (rows - 1) ||
            (rows - 1) * gsize(m->stride[plane]) + 4000 > bytes - m->offset[plane])
            return nullptr;
        visible_end[plane] = m->offset[plane] + (rows - 1) * gsize(m->stride[plane]) + 4000;
        // Native VideoMeta deserialization checks full strides from each
        // cropped plane origin, including the padding after its last row.
        const gsize origin = m->offset[plane] + 160;
        if (gsize(m->stride[plane]) > (G_MAXSIZE - origin) / rows)
            return nullptr;
        required = std::max(required, origin + rows * gsize(m->stride[plane]));
    }
    if (m->offset[0] < visible_end[1] && m->offset[1] < visible_end[0])
        return nullptr;
    return m;
}
static GstFlowReturn view_prepare(GstBaseTransform *base, GstBuffer *input, GstBuffer **output)
{
    gsize required;
    auto *m = layout(input, required);
    if (!m) {
        GST_ELEMENT_ERROR(base, STREAM, FORMAT,
                          ("SCAM requires full linear single-DMABUF NV12 with explicit VideoMeta"),
                          (nullptr));
        return GST_FLOW_ERROR;
    }
    auto *source = gst_buffer_peek_memory(input, 0);
    gsize offset, maximum;
    const gsize size = gst_memory_get_sizes(source, &offset, &maximum);
    if (offset > maximum || required > maximum - offset || required > G_MAXSSIZE) {
        GST_ELEMENT_ERROR(base, STREAM, FORMAT, ("SCAM cropped layout exceeds decoder allocation"),
                          ("requires %" G_GSIZE_FORMAT " bytes at offset %" G_GSIZE_FORMAT
                           ", allocation %" G_GSIZE_FORMAT,
                           required, offset, maximum));
        return GST_FLOW_ERROR;
    }
    // MPP truncates the GstBuffer to its video-info size after allocation.
    // Share only the additional, allocator-backed padding the reader needs.
    // The decoder buffer and its memory view keep their original sizes.
    GstMemory *pixels = size >= required
                            ? gst_memory_ref(source)
                            : gst_memory_share(source, 0, static_cast<gssize>(required));
    if (!pixels) {
        GST_ELEMENT_ERROR(base, STREAM, FORMAT, ("Cannot share SCAM decoder DMA-BUF"), (nullptr));
        return GST_FLOW_ERROR;
    }
    *output = gst_buffer_new();
    gst_buffer_append_memory(*output, pixels);
    // A custom prepare_output_buffer bypasses the base implementation's
    // copy_metadata call. Preserve timing here over the complete input range;
    // copying a zero-length region would discard the frame duration.
    if (!gst_buffer_copy_into(
            *output, input, GstBufferCopyFlags(GST_BUFFER_COPY_FLAGS | GST_BUFFER_COPY_TIMESTAMPS),
            0, -1) ||
        !gst_buffer_add_parent_buffer_meta(*output, input)) {
        gst_clear_buffer(output);
        return GST_FLOW_ERROR;
    }
    gsize offsets[GST_VIDEO_MAX_PLANES] = {m->offset[0] + 160, m->offset[1] + 160, 0, 0};
    gint strides[GST_VIDEO_MAX_PLANES] = {m->stride[0], m->stride[1], 0, 0};
    if (!gst_buffer_add_video_meta_full(*output, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_NV12,
                                        3840, 1200, 2, offsets, strides)) {
        gst_clear_buffer(output);
        return GST_FLOW_ERROR;
    }
    return GST_FLOW_OK;
}
static gboolean view_transform_meta(GstBaseTransform *, GstBuffer *, GstMeta *, GstBuffer *)
{
    return FALSE;
}
static GstFlowReturn view_transform(GstBaseTransform *base, GstBuffer *input, GstBuffer *output)
{
    auto *s = reinterpret_cast<ScamView *>(base);
    RkrobotCaptureIdentity capture{};
    GError *error = nullptr;
    if (!rkrobot_capture_identity_meta_read(input, &capture, &error) ||
        GST_BUFFER_PTS(input) != capture.pts) {
        GST_ELEMENT_ERROR(base, STREAM, FORMAT,
                          ("Capture identity/PTS was not preserved by native decoder"),
                          ("%s", error ? error->message : "PTS mismatch"));
        g_clear_error(&error);
        return GST_FLOW_ERROR;
    }
    if (s->received < 2) {
        ++s->received;
        return GST_BASE_TRANSFORM_FLOW_DROPPED;
    }
    auto *m = gst_buffer_get_video_meta(input);
    GstMapInfo map = GST_MAP_INFO_INIT;
    if (!m || !gst_buffer_map(input, &map, GST_MAP_READ))
        return GST_FLOW_ERROR;
    scam::Frame frame;
    try {
        frame = s->parser->parse(map.data, map.size, m->offset[0], m->stride[0]);
    } catch (const std::exception &e) {
        gst_buffer_unmap(input, &map);
        GST_ELEMENT_ERROR(base, STREAM, DECODE, ("SCAM metadata validation failed"),
                          ("%s", e.what()));
        return GST_FLOW_ERROR;
    }
    gst_buffer_unmap(input, &map);
    auto sensor = frame.sensor();
    if (!rkrobot_sensor_frame_meta_add(output, &sensor, &error)) {
        GST_ELEMENT_ERROR(base, STREAM, FORMAT, ("Cannot attach sensor frame metadata"),
                          ("%s", error ? error->message : "unknown"));
        g_clear_error(&error);
        return GST_FLOW_ERROR;
    }
    // Recover the ORIGINAL V4L2 identity carried through the decoder, not a new
    // numbering scheme. PTS remains the already-verified native decoder PTS.
    GST_BUFFER_OFFSET(output) = capture.sequence;
    GST_BUFFER_OFFSET_END(output) = GST_BUFFER_OFFSET_NONE;
    return GST_FLOW_OK;
}
static gboolean view_start(GstBaseTransform *base)
{
    auto *s = reinterpret_cast<ScamView *>(base);
    s->received = 0;
    return TRUE;
}
static gboolean view_event(GstBaseTransform *base, GstEvent *event)
{
    if (GST_EVENT_TYPE(event) == GST_EVENT_FLUSH_STOP)
        view_start(base);
    return GST_BASE_TRANSFORM_CLASS(scam_view_parent_class)->sink_event(base, event);
}
static void view_finalize(GObject *object)
{
    delete reinterpret_cast<ScamView *>(object)->parser;
    G_OBJECT_CLASS(scam_view_parent_class)->finalize(object);
}
static void scam_view_class_init(ScamViewClass *klass)
{
    auto *element = GST_ELEMENT_CLASS(klass);
    auto *base = GST_BASE_TRANSFORM_CLASS(klass);
    gst_element_class_set_static_metadata(
        element, "SCAM decoded stereo/sensor view", "Filter/Video",
        "Atomic stereo/IMU view without pixel copy", "RK Robot SDK");
    gst_element_class_add_static_pad_template(element, &view_sink);
    gst_element_class_add_static_pad_template(element, &view_src);
    base->transform_caps = view_caps;
    base->set_caps = view_set_caps;
    base->prepare_output_buffer = view_prepare;
    base->transform_meta = view_transform_meta;
    base->transform = view_transform;
    base->start = view_start;
    base->sink_event = view_event;
    G_OBJECT_CLASS(klass)->finalize = view_finalize;
}
static void scam_view_init(ScamView *self)
{
    self->parser = new scam::Parser;
    self->received = 0;
    gst_base_transform_set_in_place(GST_BASE_TRANSFORM(self), FALSE);
    gst_base_transform_set_passthrough(GST_BASE_TRANSFORM(self), FALSE);
}

struct ScamSource {
    GstBin parent;
    gchar *device, *selected;
    dev_t selected_id;
    GstElement *capture, *filter, *decoder, *view;
    gboolean built;
};
struct ScamSourceClass {
    GstBinClass parent;
};
static void source_interface_init(RkrobotCameraSourceInterface *iface);
G_DEFINE_TYPE_WITH_CODE(ScamSource, scam_source, GST_TYPE_BIN,
                        G_IMPLEMENT_INTERFACE(RKROBOT_TYPE_CAMERA_SOURCE, source_interface_init))
enum { PROP_0, PROP_DEVICE, PROP_WIDTH, PROP_HEIGHT, PROP_FPS_N, PROP_FPS_D };
static const gchar *views[] = {"left", "right", "stereo", nullptr};
static const gchar *properties[] = {"device", "width", "height", "fps-n", "fps-d", nullptr};
static RkrobotCameraInitialControl initial_controls[4]{};
static const RkrobotCameraSourceInfo source_info = {"stereo-imu-v2", views, properties,
                                                    initial_controls};
static const RkrobotCameraSourceInfo *get_info(RkrobotCameraSource *) { return &source_info; }
static bool qualified_usb(dev_t id)
{
    // Hardware specialization is intentional. Check USB identity by walking the
    // node's sysfs ancestry, not by a transient /dev/video number or display name.
    gchar *sysname = g_strdup_printf("/sys/dev/char/%u:%u/device", major(id), minor(id));
    gchar *resolved = realpath(sysname, nullptr);
    g_free(sysname);
    std::string path = resolved ? resolved : "";
    free(resolved);
    bool matched = false;
    while (!path.empty() && path != "/") {
        std::ifstream vendor(path + "/idVendor"), product(path + "/idProduct");
        std::string vid, pid;
        if (vendor >> vid && product >> pid) {
            matched = vid == "32e4" && pid == "e234";
            break;
        }
        auto slash = path.find_last_of('/');
        if (slash == std::string::npos)
            break;
        path.resize(slash);
    }
    return matched;
}

// Probe through the opened fd so the identity and capabilities belong to the same node.
static bool qualified_capture(const char *path, dev_t &id, std::string &problem)
{
    struct stat st {
    };
    if (stat(path, &st)) {
        if (errno != ENOENT)
            problem = std::string(path) + ": " + std::strerror(errno);
        return false;
    }
    if (!S_ISCHR(st.st_mode) || !qualified_usb(st.st_rdev))
        return false;
    const dev_t candidate_id = st.st_rdev;
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        if (errno != ENOENT && errno != ENODEV)
            problem = std::string(path) + ": " + std::strerror(errno);
        return false;
    }
    v4l2_capability cap{};
    bool ok = !fstat(fd, &st) && st.st_rdev == candidate_id && !ioctl(fd, VIDIOC_QUERYCAP, &cap);
    guint32 flags = cap.capabilities & V4L2_CAP_DEVICE_CAPS ? cap.device_caps : cap.capabilities;
    ok = ok && !std::strcmp(reinterpret_cast<const char *>(cap.driver), "uvcvideo") &&
         (flags & V4L2_CAP_VIDEO_CAPTURE) && (flags & V4L2_CAP_STREAMING);
    if (ok) {
        v4l2_format fmt{};
        fmt.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
        fmt.fmt.pix.width = 4000;
        fmt.fmt.pix.height = 1200;
        fmt.fmt.pix.pixelformat = V4L2_PIX_FMT_MJPEG;
        ok = !ioctl(fd, VIDIOC_TRY_FMT, &fmt) && fmt.fmt.pix.pixelformat == V4L2_PIX_FMT_MJPEG &&
             fmt.fmt.pix.width == 4000 && fmt.fmt.pix.height == 1200;
    }
    close(fd);
    id = st.st_rdev;
    return ok;
}

using CaptureProbe = bool (*)(const char *, dev_t &, std::string &);

static std::string select_device(const char *pattern, CaptureProbe probe, std::string &selected,
                                 dev_t &selected_id)
{
    if (!pattern || !g_path_is_absolute(pattern))
        return "Expected an absolute SCAM device path";
    glob_t paths{};
    const auto on_error = [](const char *, int code) {
        return int(code != ENOENT && code != ENOTDIR);
    };
    const int rc = glob(pattern, GLOB_NOSORT, on_error, &paths);
    std::string problem;
    if (rc && rc != GLOB_NOMATCH)
        problem = "Cannot enumerate SCAM device selector";
    for (size_t i = 0; i < paths.gl_pathc && problem.empty(); ++i) {
        dev_t id{};
        const char *path = paths.gl_pathv[i];
        if (!probe(path, id, problem))
            continue;
        if (!selected.empty() && id != selected_id) {
            problem = "Multiple qualified SCAM nodes: " + selected + " and " + path;
            break;
        }
        selected = path;
        selected_id = id;
    }
    globfree(&paths);
    if (problem.empty() && selected.empty())
        return "No qualified SCAM capture node";
    return problem;
}

static gchar *resolve(RkrobotCameraSource *source, GError **error)
{
    auto *s = reinterpret_cast<ScamSource *>(source);
    std::string problem;
    if (!s->selected) {
        std::string selected;
        problem = select_device(s->device, qualified_capture, selected, s->selected_id);
        if (problem.empty())
            s->selected = g_strdup(selected.c_str());
    }
    if (!problem.empty()) {
        g_set_error(error, RKROBOT_CAMERA_SOURCE_ERROR, RKROBOT_CAMERA_SOURCE_INVALID_ARGUMENT,
                    "%s (device=%s)", problem.c_str(), s->device ? s->device : "");
        return nullptr;
    }
    return g_strdup_printf("v4l2:%u:%u", major(s->selected_id), minor(s->selected_id));
}
namespace
{
struct ControlDevice {
    int fd;
    explicit ControlDevice(RkrobotCameraSource *source)
    {
        const auto *s = reinterpret_cast<ScamSource *>(source);
        const auto *path = s->selected;
        fd = path ? open(path, O_RDWR | O_NONBLOCK | O_CLOEXEC) : -1;
        struct stat st {
        };
        if (fd >= 0 && (fstat(fd, &st) || st.st_rdev != s->selected_id)) {
            close(fd);
            fd = -1;
        }
    }
    ~ControlDevice()
    {
        if (fd >= 0)
            close(fd);
    }
    template <class T> bool request(unsigned long op, T &arg) const
    {
        if (fd < 0)
            return false;
        int result;
        do {
            result = ioctl(fd, op, &arg);
        } while (result < 0 && errno == EINTR);
        return result == 0;
    }
};

struct Field {
    guint32 id;
    const char *key;
    const char *unit;
};
constexpr Field exposure_fields[] = {
    {V4L2_CID_EXPOSURE_ABSOLUTE, "exposure_uvc_code", "native-code"},
    {V4L2_CID_GAIN, "gain_uvc_code", "native-code"}};
constexpr Field wb_fields[] = {
    {V4L2_CID_WHITE_BALANCE_TEMPERATURE, "temperature_kelvin", "kelvin"}};
void add(GVariantBuilder &b, const char *key, GVariant *value)
{
    g_variant_builder_add(&b, "{sv}", key, value);
}
struct Dict : GVariantBuilder {
    Dict() { g_variant_builder_init(this, G_VARIANT_TYPE_VARDICT); }
    GVariant *end() { return g_variant_builder_end(this); }
};

struct Setting {
    guint32 id;
    gint value;
    gint previous = 0;
};
bool write_checked(ControlDevice &dev, guint32 id, int value)
{
    v4l2_control target{id, value}, actual{id, 0};
    return dev.request(VIDIOC_S_CTRL, target) && dev.request(VIDIOC_G_CTRL, actual) &&
           actual.value == value;
}
gboolean apply(ControlDevice &dev, std::vector<Setting> settings, GError **error)
{
    for (auto &setting : settings) {
        v4l2_queryctrl q{};
        q.id = setting.id;
        v4l2_control prev{setting.id, 0};
        if (!dev.request(VIDIOC_QUERYCTRL, q) || !dev.request(VIDIOC_G_CTRL, prev) ||
            (q.flags & (V4L2_CTRL_FLAG_DISABLED | V4L2_CTRL_FLAG_READ_ONLY)) ||
            setting.value < q.minimum || setting.value > q.maximum ||
            (q.step > 0 && (gint64(setting.value) - q.minimum) % q.step)) {
            g_set_error(error, RKROBOT_CAMERA_SOURCE_ERROR, RKROBOT_CAMERA_SOURCE_OUT_OF_RANGE,
                        "Unsupported or out-of-range UVC control 0x%x", setting.id);
            return FALSE;
        }
        setting.previous = prev.value;
    }
    for (size_t i = 0; i < settings.size(); ++i) {
        if (write_checked(dev, settings[i].id, settings[i].value))
            continue;
        bool restored = true;
        for (size_t n = i + 1; n > 0; --n) {
            const auto &s = settings[n - 1];
            if (!write_checked(dev, s.id, s.previous))
                restored = false;
        }
        g_set_error(error, RKROBOT_CAMERA_SOURCE_ERROR,
                    restored ? RKROBOT_CAMERA_SOURCE_BACKEND_FAILURE
                             : RKROBOT_CAMERA_SOURCE_PARTIAL_APPLY,
                    "UVC control 0x%x failed readback; rollback %s", settings[i].id,
                    restored ? "verified" : "incomplete");
        return FALSE;
    }
    return TRUE;
}
guint32 mode_id(bool wb) { return wb ? V4L2_CID_AUTO_WHITE_BALANCE : V4L2_CID_EXPOSURE_AUTO; }
int manual_mode(bool wb) { return wb ? 0 : V4L2_EXPOSURE_MANUAL; }
} // namespace
static GVariant *control_capabilities(RkrobotCameraSource *source, GError **)
{
    ControlDevice dev(source);
    Dict result;
    for (bool wb : {false, true}) {
        Dict group;
        v4l2_queryctrl mode{};
        mode.id = mode_id(wb);
        bool supported = dev.request(VIDIOC_QUERYCTRL, mode) &&
                         !(mode.flags & (V4L2_CTRL_FLAG_DISABLED | V4L2_CTRL_FLAG_READ_ONLY));
        if (supported && !wb) {
            v4l2_querymenu menu{};
            menu.id = mode.id;
            menu.index = V4L2_EXPOSURE_MANUAL;
            supported = dev.request(VIDIOC_QUERYMENU, menu);
        }
        const Field *fields = wb ? wb_fields : exposure_fields;
        int count = wb ? 1 : 2;
        v4l2_queryctrl ranges[2]{};
        for (int i = 0; i < count; ++i) {
            auto &q = ranges[i];
            q.id = fields[i].id;
            supported = supported && dev.request(VIDIOC_QUERYCTRL, q) && q.minimum >= 0 &&
                        !(q.flags & (V4L2_CTRL_FLAG_DISABLED | V4L2_CTRL_FLAG_READ_ONLY));
        }
        const char *modes[] = {"manual"};
        add(group, "supported", g_variant_new_boolean(supported));
        add(group, "mutable_while_streaming", g_variant_new_boolean(supported));
        add(group, "modes", g_variant_new_strv(modes, supported ? 1 : 0));
        if (supported) {
            const char *keys[2]{};
            for (int i = 0; i < count; ++i) {
                Dict field;
                keys[i] = fields[i].key;
                add(field, "type", g_variant_new_string("u"));
                add(field, "unit", g_variant_new_string(fields[i].unit));
                add(field, "min", g_variant_new_uint32(ranges[i].minimum));
                add(field, "max", g_variant_new_uint32(ranges[i].maximum));
                add(field, "step", g_variant_new_uint32(ranges[i].step));
                add(field, "writable", g_variant_new_boolean(TRUE));
                add(field, "bounds_known", g_variant_new_boolean(TRUE));
                add(group, keys[i], field.end());
            }
            add(group, "manual_required_fields", g_variant_new_strv(keys, count));
        } else
            add(group, "reason", g_variant_new_string("UVC manual controls unavailable"));
        add(result, wb ? "white_balance" : "exposure", group.end());
    }
    return g_variant_ref_sink(result.end());
}
static GVariant *read_control(RkrobotCameraSource *source, gboolean wb,
                              GError **error)
{
    ControlDevice dev(source);
    v4l2_control mode{mode_id(wb), 0};
    int values[2]{};
    const Field *fields = wb ? wb_fields : exposure_fields;
    int count = wb ? 1 : 2;
    bool ok = dev.request(VIDIOC_G_CTRL, mode);
    for (int i = 0; ok && i < count; ++i) {
        v4l2_control value{fields[i].id, 0};
        ok = dev.request(VIDIOC_G_CTRL, value) && value.value >= 0;
        values[i] = value.value;
    }
    if (!ok) {
        g_set_error_literal(error, RKROBOT_CAMERA_SOURCE_ERROR,
                            RKROBOT_CAMERA_SOURCE_BACKEND_FAILURE, "UVC read failed");
        return nullptr;
    }
    Dict reported;
    add(reported, "mode", g_variant_new_string(mode.value == manual_mode(wb) ? "manual" : "auto"));
    for (int i = 0; i < count; ++i)
        add(reported, fields[i].key, g_variant_new_uint32(values[i]));
    return g_variant_ref_sink(reported.end());
}
static gboolean write_control(RkrobotCameraSource *source, GVariant *request, gboolean wb,
                              GError **error)
{
    const char *mode = nullptr;
    int count = wb ? 1 : 2;
    const Field *fields = wb ? wb_fields : exposure_fields;
    bool valid = g_variant_n_children(request) == guint(count + 1) &&
                 g_variant_lookup(request, "mode", "&s", &mode) && g_str_equal(mode, "manual");
    std::vector<Setting> settings{{mode_id(wb), manual_mode(wb)}};
    for (int i = 0; valid && i < count; ++i) {
        guint32 value = 0;
        valid = g_variant_lookup(request, fields[i].key, "u", &value) && value <= G_MAXINT;
        if (valid)
            settings.push_back({fields[i].id, int(value)});
    }
    if (!valid) {
        g_set_error_literal(error, RKROBOT_CAMERA_SOURCE_ERROR,
                            RKROBOT_CAMERA_SOURCE_INVALID_ARGUMENT,
                            "Expected advertised manual control fields");
        return FALSE;
    }
    ControlDevice dev(source);
    return apply(dev, settings, error);
}
// These native codes deliberately do not promise UVC time or gain conversion.
static gboolean initialize_controls(RkrobotCameraSource *source, GVariant *initial, GError **error)
{
    guint32 exposure_code = 0, gain_code = 0, temperature = 0;
    if (g_variant_n_children(initial) != 3 ||
        !g_variant_lookup(initial, "exposure_uvc_code", "u", &exposure_code) ||
        !g_variant_lookup(initial, "gain_uvc_code", "u", &gain_code) ||
        !g_variant_lookup(initial, "white_balance_temperature_kelvin", "u", &temperature) ||
        !exposure_code || exposure_code > G_MAXINT || gain_code > G_MAXINT || !temperature ||
        temperature > G_MAXINT) {
        g_set_error_literal(error, RKROBOT_CAMERA_SOURCE_ERROR,
                            RKROBOT_CAMERA_SOURCE_INVALID_ARGUMENT,
                            "SCAM fixed controls require exposure_uvc_code, gain_uvc_code and "
                            "white_balance_temperature_kelvin");
        return FALSE;
    }

    ControlDevice dev(source);
    return apply(dev,
                 {{V4L2_CID_EXPOSURE_AUTO, V4L2_EXPOSURE_MANUAL},
                  {V4L2_CID_AUTO_WHITE_BALANCE, 0},
                  {V4L2_CID_EXPOSURE_ABSOLUTE, int(exposure_code)},
                  {V4L2_CID_GAIN, int(gain_code)},
                  {V4L2_CID_WHITE_BALANCE_TEMPERATURE, int(temperature)}},
                 error);
}
static void source_interface_init(RkrobotCameraSourceInterface *iface)
{
    iface->get_info = get_info;
    iface->resolve = resolve;
    iface->control_capabilities = control_capabilities;
    iface->read_control = read_control;
    iface->write_control = write_control;
    iface->initialize = initialize_controls;
}
static void set_property(GObject *object, guint id, const GValue *value, GParamSpec *spec)
{
    auto *s = reinterpret_cast<ScamSource *>(object);
    if (id == PROP_DEVICE) {
        g_clear_pointer(&s->selected, g_free);
        g_free(s->device);
        s->device = g_value_dup_string(value);
    } else if (id < PROP_WIDTH || id > PROP_FPS_D)
        G_OBJECT_WARN_INVALID_PROPERTY_ID(object, id, spec);
}
static void get_property(GObject *object, guint id, GValue *value, GParamSpec *spec)
{
    auto *s = reinterpret_cast<ScamSource *>(object);
    switch (id) {
    case PROP_DEVICE:
        g_value_set_string(value, s->device);
        break;
    case PROP_WIDTH:
        g_value_set_uint(value, 4000);
        break;
    case PROP_HEIGHT:
        g_value_set_uint(value, 1200);
        break;
    case PROP_FPS_N:
        g_value_set_uint(value, 30);
        break;
    case PROP_FPS_D:
        g_value_set_uint(value, 1);
        break;
    default:
        G_OBJECT_WARN_INVALID_PROPERTY_ID(object, id, spec);
    }
}
static GstPadProbeReturn capture_identity(GstPad *, GstPadProbeInfo *probe, gpointer source)
{
    GstBuffer *buffer = GST_PAD_PROBE_INFO_BUFFER(probe);
    if (!buffer)
        return GST_PAD_PROBE_OK;
    buffer = gst_buffer_make_writable(buffer);
    GST_PAD_PROBE_INFO_DATA(probe) = buffer;
    RkrobotCaptureIdentity identity{GST_BUFFER_OFFSET(buffer), GST_BUFFER_PTS(buffer),
                                    GST_BUFFER_DURATION(buffer)};
    GError *error = nullptr;
    if (!rkrobot_capture_identity_meta_add(buffer, &identity, &error)) {
        GST_ELEMENT_ERROR(source, STREAM, FORMAT, ("Native capture identity unavailable"),
                          ("%s", error ? error->message : "unknown"));
        g_clear_error(&error);
        return GST_PAD_PROBE_DROP;
    }
    return GST_PAD_PROBE_OK;
}
static bool build(ScamSource *s)
{
    if (s->built)
        return true;
    if (s->capture)
        return false; // A previous partial construction cannot be reused.
    auto *capture = gst_element_factory_make("v4l2src", "capture");
    auto *filter = gst_element_factory_make("capsfilter", "capture-format");
    auto *decoder = gst_element_factory_make("mppjpegdec", "hardware-decode");
    auto *view = GST_ELEMENT(g_object_new(scam_view_get_type(), nullptr));
    if (!capture || !filter || !decoder || !view) {
        if (capture)
            gst_object_unref(capture);
        if (filter)
            gst_object_unref(filter);
        if (decoder)
            gst_object_unref(decoder);
        if (view)
            gst_object_unref(view);
        return false;
    }
    s->capture = capture;
    s->filter = filter;
    s->decoder = decoder;
    s->view = view;
    gst_bin_add_many(GST_BIN(s), capture, filter, decoder, view, nullptr);
    gst_util_set_object_arg(G_OBJECT(capture), "io-mode", "mmap");
    GstCaps *caps = gst_caps_from_string("image/jpeg,width=4000,height=1200,framerate=30/1");
    g_object_set(filter, "caps", caps, nullptr);
    gst_caps_unref(caps);
    g_object_set(decoder, "format", GST_VIDEO_FORMAT_NV12, nullptr);
    if (!gst_element_link_many(capture, filter, decoder, view, nullptr))
        return false;
    GstPad *pad = gst_element_get_static_pad(capture, "src");
    gst_pad_add_probe(pad, GST_PAD_PROBE_TYPE_BUFFER, capture_identity, s, nullptr);
    gst_object_unref(pad);
    pad = gst_element_get_static_pad(view, "src");
    GstPad *ghost = gst_element_get_static_pad(GST_ELEMENT(s), "src");
    s->built = gst_ghost_pad_set_target(GST_GHOST_PAD(ghost), pad);
    gst_object_unref(pad);
    gst_object_unref(ghost);
    return s->built;
}
static GstStateChangeReturn change_state(GstElement *element, GstStateChange transition)
{
    auto *s = reinterpret_cast<ScamSource *>(element);
    if (transition == GST_STATE_CHANGE_NULL_TO_READY) {
        GError *error = nullptr;
        gchar *identity = resolve(RKROBOT_CAMERA_SOURCE(s), &error);
        if (!identity) {
            GST_ELEMENT_ERROR(s, RESOURCE, SETTINGS, ("Invalid SCAM device"),
                              ("%s", error ? error->message : "unknown"));
            g_clear_error(&error);
            return GST_STATE_CHANGE_FAILURE;
        }
        g_free(identity);
        struct stat st {
        };
        if (stat(s->selected, &st) || st.st_rdev != s->selected_id) {
            GST_ELEMENT_ERROR(s, RESOURCE, NOT_FOUND, ("Selected SCAM node changed before capture"),
                              ("%s", s->selected));
            return GST_STATE_CHANGE_FAILURE;
        }
        if (!build(s)) {
            GST_ELEMENT_ERROR(s, CORE, MISSING_PLUGIN,
                              ("Native V4L2/MPP SCAM elements unavailable or incompatible"),
                              (nullptr));
            return GST_STATE_CHANGE_FAILURE;
        }
        g_object_set(s->capture, "device", s->selected, nullptr);
    }
    return GST_ELEMENT_CLASS(scam_source_parent_class)->change_state(element, transition);
}
static void source_finalize(GObject *object)
{
    g_free(reinterpret_cast<ScamSource *>(object)->selected);
    g_free(reinterpret_cast<ScamSource *>(object)->device);
    G_OBJECT_CLASS(scam_source_parent_class)->finalize(object);
}
static void scam_source_class_init(ScamSourceClass *klass)
{
    auto *object = G_OBJECT_CLASS(klass);
    auto *element = GST_ELEMENT_CLASS(klass);
    object->set_property = set_property;
    object->get_property = get_property;
    object->finalize = source_finalize;
    auto flags = GParamFlags(G_PARAM_READWRITE | G_PARAM_STATIC_STRINGS);
    auto readable = GParamFlags(G_PARAM_READABLE | G_PARAM_STATIC_STRINGS);
    initial_controls[0] = {"exposure_uvc_code",
                           g_param_spec_uint("exposure-uvc-code", "Exposure code",
                                             "Device-native exposure code", 1, G_MAXINT, 1,
                                             readable)};
    initial_controls[1] = {"gain_uvc_code",
                           g_param_spec_uint("gain-uvc-code", "Gain code",
                                             "Device-native gain code", 0, G_MAXINT, 0, readable)};
    initial_controls[2] = {"white_balance_temperature_kelvin",
                           g_param_spec_uint("white-balance-temperature-kelvin",
                                             "White balance temperature", "Kelvin", 1, G_MAXINT, 1,
                                             readable)};
    g_object_class_install_property(
        object, PROP_DEVICE,
        g_param_spec_string(
            "device", "Device",
            "Absolute UVC path or filename glob selecting one qualified SCAM capture node", nullptr,
            flags));
    g_object_class_install_property(
        object, PROP_WIDTH,
        g_param_spec_uint("width", "Width", "Qualified encoded width", 4000, 4000, 4000, flags));
    g_object_class_install_property(
        object, PROP_HEIGHT,
        g_param_spec_uint("height", "Height", "Qualified encoded height", 1200, 1200, 1200, flags));
    g_object_class_install_property(object, PROP_FPS_N,
                                    g_param_spec_uint("fps-n", "FPS numerator",
                                                      "Qualified capture frame rate", 30, 30, 30,
                                                      flags));
    g_object_class_install_property(object, PROP_FPS_D,
                                    g_param_spec_uint("fps-d", "FPS denominator",
                                                      "Qualified capture frame rate", 1, 1, 1,
                                                      flags));
    gst_element_class_set_static_metadata(element, "SCAM stereo/IMU hardware source",
                                          "Source/Video", "Native UVC/MPP full frame-group source",
                                          "RK Robot SDK");
    gst_element_class_add_static_pad_template(element, &view_src);
    element->change_state = change_state;
}
static void scam_source_init(ScamSource *self)
{
    self->device = nullptr;
    self->capture = self->filter = self->decoder = self->view = nullptr;
    self->built = FALSE;
    gst_element_add_pad(GST_ELEMENT(self), gst_ghost_pad_new_no_target("src", GST_PAD_SRC));
    rkrobot_sensor_frame_meta_register();
    rkrobot_capture_identity_meta_register();
}
static gboolean plugin_init(GstPlugin *plugin)
{
    return gst_element_register(plugin, "rkrobotscamsrc", GST_RANK_NONE, scam_source_get_type());
}
#ifndef PACKAGE
#define PACKAGE "rkrobot-camera-scam"
#endif
GST_PLUGIN_DEFINE(GST_VERSION_MAJOR, GST_VERSION_MINOR, rkrobotscam,
                  "SCAM native stereo/sensor source", plugin_init, "0.1", "GPL", "CamIO",
                  "https://github.com/horizon105457/camio")
