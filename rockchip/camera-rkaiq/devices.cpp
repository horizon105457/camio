#include "devices.hpp"
#include <cerrno>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <fcntl.h>
#include <linux/media.h>
#include <linux/v4l2-subdev.h>
#include <stdexcept>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <vector>

namespace camera
{
namespace
{
struct Fd {
    int value;
    ~Fd()
    {
        if (value >= 0)
            close(value);
    }
};
std::vector<std::filesystem::path> media_devices()
{
    std::vector<std::filesystem::path> result;
    if (!std::filesystem::exists("/sys/bus/media/devices"))
        return result;
    for (const auto &entry : std::filesystem::directory_iterator("/sys/bus/media/devices"))
        result.emplace_back("/dev/" + entry.path().filename().string());
    return result;
}
std::string device_node(guint major_value, guint minor_value)
{
    std::filesystem::path sys =
        "/sys/dev/char/" + std::to_string(major_value) + ":" + std::to_string(minor_value);
    auto real = std::filesystem::canonical(sys);
    std::string path = "/dev/" + real.filename().string();
    struct stat st {
    };
    if (stat(path.c_str(), &st) || !S_ISCHR(st.st_mode) || major(st.st_rdev) != major_value ||
        minor(st.st_rdev) != minor_value)
        throw std::runtime_error(
            "media entity device mapping changed or is not a character device");
    return path;
}
std::vector<media_entity_desc> entities(int fd)
{
    std::vector<media_entity_desc> result;
    media_entity_desc entity{};
    entity.id = MEDIA_ENT_ID_FLAG_NEXT;
    while (ioctl(fd, MEDIA_IOC_ENUM_ENTITIES, &entity) == 0) {
        result.push_back(entity);
        entity.id |= MEDIA_ENT_ID_FLAG_NEXT;
    }
    if (errno != EINVAL)
        throw std::runtime_error("MEDIA_IOC_ENUM_ENTITIES failed");
    return result;
}
void verify_metadata_graph(AiqMetadataLayout layout, const std::vector<media_entity_desc> &graph)
{
    if (!layout.params_bytes && !layout.statistics_bytes)
        return; // ISP30 behavior stays unchanged.
    std::vector<std::string> params, stats;
    for (const auto &entity : graph) {
        if (std::string(entity.name) == "rkisp-input-params")
            params.push_back(device_node(entity.dev.major, entity.dev.minor));
        if (std::string(entity.name) == "rkisp-statistics")
            stats.push_back(device_node(entity.dev.major, entity.dev.minor));
    }
    if (params.size() != 1 || stats.size() != 1)
        throw std::runtime_error(
            "selected ISP39 media graph needs unique params/statistics metadata nodes");
    Fd p{open(params[0].c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC)};
    Fd s{open(stats[0].c_str(), O_RDONLY | O_NONBLOCK | O_CLOEXEC)};
    if (p.value < 0 || s.value < 0)
        throw std::runtime_error("cannot inspect selected ISP39 metadata nodes");
    verify_aiq_metadata(layout, query_aiq_metadata(p.value, true),
                        query_aiq_metadata(s.value, false));
}
} // namespace

MetadataFormat query_aiq_metadata(int fd, bool parameters)
{
    v4l2_format format{};
    format.type = parameters ? V4L2_BUF_TYPE_META_OUTPUT : V4L2_BUF_TYPE_META_CAPTURE;
    if (ioctl(fd, VIDIOC_G_FMT, &format))
        throw std::runtime_error("cannot read ISP39 metadata format");
    return {format.type, format.fmt.meta.dataformat, format.fmt.meta.buffersize};
}
void verify_aiq_metadata(AiqMetadataLayout layout, MetadataFormat params, MetadataFormat stats)
{
    if (!layout.params_bytes && !layout.statistics_bytes)
        return;
    // Single-instance only. Candidate unite layouts have no qualified pairing;
    // accepting an arbitrary multiple could hide a different kernel ABI.
    if (!layout.params_bytes || !layout.statistics_bytes ||
        params.type != V4L2_BUF_TYPE_META_OUTPUT || stats.type != V4L2_BUF_TYPE_META_CAPTURE ||
        params.format != V4L2_META_FMT_RK_ISP1_PARAMS ||
        stats.format != V4L2_META_FMT_RK_ISP1_STAT_3A || params.bytes != layout.params_bytes ||
        stats.bytes != layout.statistics_bytes)
        throw std::runtime_error(
            "ISP39 metadata ABI mismatch or unsupported unite layout; RKAIQ startup refused");
}
std::vector<CaptureCandidate> discover_csi(const Config &c, std::unique_ptr<AiqBackend> &backend)
{
    std::vector<CaptureCandidate> candidates;
    for (const auto &path : media_devices()) {
        Fd fd{open(path.c_str(), O_RDONLY | O_CLOEXEC)};
        if (fd.value < 0)
            throw std::runtime_error("cannot open media device " + path.string());
        media_device_info info{};
        if (ioctl(fd.value, MEDIA_IOC_DEVICE_INFO, &info))
            throw std::runtime_error("cannot query media device");
        if (std::string(info.driver).rfind("rkisp", 0) != 0 ||
            (!c.media_bus_info.empty() && c.media_bus_info != info.bus_info))
            continue;
        auto graph = entities(fd.value);
        for (const auto &entity : graph) {
            if (std::string(entity.name) !=
                (c.capture_entity.empty() ? "rkisp_mainpath" : c.capture_entity))
                continue;
            if (!backend)
                backend = make_aiq_backend(c.aiq_backend, system_aiq_compatible());
            verify_metadata_graph(backend->metadata_layout(), graph);
            std::string node = device_node(entity.dev.major, entity.dev.minor);
            std::string sensor = backend->bound_sensor(node);
            if (!sensor.empty())
                candidates.push_back({node, sensor, entity.name, info.bus_info});
        }
    }
    return candidates;
}
void verify_sensor_mode(Config &c)
{
    std::vector<std::string> candidates;
    for (const auto &path : media_devices()) {
        Fd fd{open(path.c_str(), O_RDONLY | O_CLOEXEC)};
        if (fd.value < 0)
            throw std::runtime_error("cannot open media device");
        for (const auto &entity : entities(fd.value))
            if (c.sensor_entity == entity.name)
                candidates.push_back(device_node(entity.dev.major, entity.dev.minor));
    }
    if (candidates.size() != 1)
        throw std::runtime_error("configured CSI sensor entity is missing or ambiguous");
    Fd fd{open(candidates[0].c_str(), O_RDWR | O_CLOEXEC)};
    if (fd.value < 0)
        throw std::runtime_error("cannot open configured CSI sensor subdevice");
    v4l2_subdev_format fmt{};
    fmt.which = V4L2_SUBDEV_FORMAT_ACTIVE;
    if (ioctl(fd.value, VIDIOC_SUBDEV_G_FMT, &fmt) || fmt.format.width < c.width ||
        fmt.format.height < c.height || (c.sensor_width && fmt.format.width != c.sensor_width) ||
        (c.sensor_height && fmt.format.height != c.sensor_height))
        throw std::runtime_error(
            "active CSI sensor mode differs from configured sensor width/height");
    c.sensor_width = fmt.format.width;
    c.sensor_height = fmt.format.height;
    v4l2_subdev_frame_interval interval{};
    if (ioctl(fd.value, VIDIOC_SUBDEV_G_FRAME_INTERVAL, &interval) ||
        !interval.interval.numerator || !interval.interval.denominator ||
        static_cast<guint64>(interval.interval.denominator) * c.fps_d !=
            static_cast<guint64>(c.fps_n) * interval.interval.numerator)
        throw std::runtime_error(
            "CSI sensor reported mode interval differs from configured output rate");
    g_message(
        "CSI mode verified: %s %ux%u interval=%u/%u (reported mode, not measured new-frame rate)",
        c.sensor_entity.c_str(), fmt.format.width, fmt.format.height, interval.interval.numerator,
        interval.interval.denominator);
}

} // namespace camera
