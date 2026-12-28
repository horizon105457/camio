#include "parser.hpp"
#include <cstring>
#include <stdexcept>
namespace scam
{
namespace
{
uint32_t be32(const uint8_t *p)
{
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}
int16_t be16(const uint8_t *p) { return static_cast<int16_t>((uint16_t(p[0]) << 8) | p[1]); }
} // namespace
RkrobotSensorFrame Frame::sensor() const
{
    return {start,
            end,
            .1220703125,
            .030517578125,
            RKROBOT_SENSOR_SCALE_VENDOR_UNVERIFIED,
            static_cast<guint32>(imu.size()),
            imu.data()};
}
Frame Parser::parse(const uint8_t *data, size_t bytes, size_t y_offset, size_t stride)
{
    if (!data || stride < 160 || stride > (SIZE_MAX - 160) / 764 || y_offset > bytes ||
        bytes - y_offset < 764 * stride + 160)
        throw std::runtime_error("truncated or unsupported metadata plane");
    // Sample the center scanline of each eight-line cell, away from JPEG edge ringing.
    for (size_t row = 0; row < 96; ++row)
        std::memcpy(scratch.data() + row * 160, data + y_offset + (row * 8 + 4) * stride, 160);
    std::array<uint8_t, 192> wire{};
    for (size_t row = 0; row < 96; ++row) {
        const auto *p = scratch.data() + row * 160;
        for (size_t k = 0; k < 4; ++k)
            if (p[k] <= 220)
                throw std::runtime_error("invalid metadata prefix");
        size_t j = 0;
        while (j + 1 < 160 && (p[j] > 219 || p[j + 1] > 219))
            ++j;
        j += 4;
        unsigned n = 0;
        uint16_t bits = 0;
        for (; j + 1 < 160; j += 8) {
            unsigned v = unsigned(p[j]) + p[j + 1];
            if (v > 439)
                break;
            if (n < 16)
                bits |= (v > 99) << n;
            ++n;
        }
        if (n != 16)
            throw std::runtime_error("invalid metadata bit length");
        wire[2 * row] = static_cast<uint8_t>(bits);
        wire[2 * row + 1] = static_cast<uint8_t>(bits >> 8);
    }
    static const uint8_t descriptor[8] = {0x10, 0x1b, 0, 0, 0, 0, 0, 0};
    if (std::memcmp(wire.data(), descriptor, 8))
        throw std::runtime_error("unsupported SCAM group descriptor");
    Frame frame;
    frame.start = be32(wire.data() + 8);
    frame.end = be32(wire.data() + 12);
    for (size_t i = 0; i < imu_count; ++i) {
        const uint8_t *p = wire.data() + 16 + 16 * i;
        auto &sample = frame.imu[i];
        sample.device_time_us = be32(p);
        for (size_t j = 0; j < 3; ++j) {
            sample.acceleration_raw[j] = be16(p + 4 + 2 * j);
            sample.angular_velocity_raw[j] = be16(p + 10 + 2 * j);
        }
    }
    return frame;
}
} // namespace scam
