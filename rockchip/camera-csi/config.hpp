#pragma once
#include <glib.h>
#include <string>
namespace camera
{
// Backend-private options, populated only from declared GObject properties.
// There is no INI parser, source auto-selection, or persisted control state here.
struct Config {
    std::string source = "csi";
    std::string sensor_entity, capture_entity, media_bus_info, device;
    std::string iq_directory, iq_file, aiq_backend = "auto";
    guint width = 0, height = 0, fps_n = 0, fps_d = 0;
    guint sensor_width = 0, sensor_height = 0, capture_buffers = 0;
};
} // namespace camera
