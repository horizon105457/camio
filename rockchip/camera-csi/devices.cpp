#include "devices.hpp"
namespace camera
{
CaptureCandidate choose_capture(const Config &c, const std::vector<CaptureCandidate> &candidates)
{
    std::vector<CaptureCandidate> matches;
    for (const auto &candidate : candidates) {
        if (candidate.source != "csi")
            continue;
        if ((!c.device.empty() && c.device != candidate.device) ||
            (!c.sensor_entity.empty() && c.sensor_entity != candidate.sensor_entity) ||
            (!c.capture_entity.empty() && c.capture_entity != candidate.capture_entity) ||
            (!c.media_bus_info.empty() && c.media_bus_info != candidate.media_bus_info))
            continue;
        matches.push_back(candidate);
    }
    if (candidates.empty())
        throw std::runtime_error("no eligible CSI source discovered");
    if (matches.empty())
        throw std::runtime_error("no CSI source matches configured selectors");
    if (matches.size() != 1)
        throw std::runtime_error("multiple CSI sources match configured selectors");
    return matches.front();
}
std::string select_capture_device(Config &c, std::unique_ptr<AiqBackend> &backend)
{
    backend = make_camera_platform();
    std::vector<CaptureCandidate> candidates;
    backend->discover(c, candidates);
    auto chosen = choose_capture(c, candidates);
    c.device = chosen.device;
    c.sensor_entity = chosen.sensor_entity;
    c.capture_entity = chosen.capture_entity;
    c.media_bus_info = chosen.media_bus_info;
    return chosen.device;
}
} // namespace camera
