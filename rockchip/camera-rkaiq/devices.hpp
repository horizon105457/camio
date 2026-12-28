#pragma once
#include "aiq_backend.hpp"
#include <linux/videodev2.h>
#include <vector>
namespace camera
{
struct CaptureCandidate {
    std::string device, sensor_entity, capture_entity, media_bus_info;
};
struct MetadataFormat {
    unsigned type = 0, format = 0, bytes = 0;
};
MetadataFormat query_aiq_metadata(int fd, bool parameters);
void verify_aiq_metadata(AiqMetadataLayout, MetadataFormat, MetadataFormat);
std::vector<CaptureCandidate> discover_csi(const Config &, std::unique_ptr<AiqBackend> &);
void verify_sensor_mode(Config &);
} // namespace camera
