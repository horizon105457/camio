#pragma once
#include <rkrobot/sensor-frame.h>
#include <array>
#include <cstddef>
#include <cstdint>
namespace scam
{
constexpr size_t imu_count = 11;
struct Frame {
    uint32_t start = 0, end = 0;
    std::array<RkrobotImuSample, imu_count> imu{};
    RkrobotSensorFrame sensor() const;
};
class Parser
{
    std::array<uint8_t, 15360> scratch{};

  public:
    Frame parse(const uint8_t *data, size_t bytes, size_t y_offset, size_t stride);
};
} // namespace scam
