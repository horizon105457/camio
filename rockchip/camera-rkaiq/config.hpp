#pragma once
#include <glib.h>
#include <string>
namespace camera
{
struct Config {
    std::string sensor_entity, capture_entity, media_bus_info, device;
    std::string iq_directory = "/etc/iqfiles", iq_file, aiq_backend = "auto";
    guint width = 0, height = 0, fps_n = 0, fps_d = 0, sensor_width = 0, sensor_height = 0;
};
} // namespace camera
