#include "../parser.hpp"
#include <algorithm>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <vector>
static void be32(uint8_t *p, uint32_t v)
{
    p[0] = v >> 24;
    p[1] = v >> 16;
    p[2] = v >> 8;
    p[3] = v;
}
static std::vector<uint8_t> pixels(uint32_t start, uint16_t first_ax = 1, bool sentinel = false,
                                   const std::array<uint32_t, 11> *times = nullptr)
{
    std::array<uint8_t, 192> raw{};
    raw[0] = 0x10;
    raw[1] = 0x1b;
    be32(raw.data() + 8, start);
    be32(raw.data() + 12, start + 10000);
    for (size_t i = 0; i < 11; ++i) {
        be32(raw.data() + 16 + 16 * i, times ? (*times)[i] : start - 1000 + 3333 * i);
        for (size_t j = 0; j < 6; ++j) {
            uint16_t value = static_cast<uint16_t>(j + 1);
            if (i == 0 && j == 0)
                value = first_ax;
            if (i == 0 && j == 3 && sentinel)
                value = 0x8000;
            raw[20 + 16 * i + 2 * j] = value >> 8;
            raw[21 + 16 * i + 2 * j] = value;
        }
    }
    std::vector<uint8_t> data(4000 * 1200 * 3 / 2, 0);
    for (size_t r = 0; r < 96; ++r) {
        auto *p = data.data() + (r * 8 + 4) * 4000;
        std::fill(p, p + 160, 255);
        p[4] = p[5] = 0;
        uint16_t value = raw[2 * r] | (raw[2 * r + 1] << 8);
        for (size_t k = 0; k < 16; ++k)
            p[8 + 8 * k] = p[9 + 8 * k] = (value & (1u << k)) ? 50 : 0;
    }
    return data;
}
static void rejects(const std::function<void()> &fn)
{
    bool rejected = false;
    try {
        fn();
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    if (!rejected)
        throw std::runtime_error("invalid frame accepted");
}
int main()
{
    try {
        scam::Parser parser;
        auto data = pixels(0xfffffff0u);
        auto first = parser.parse(data.data(), data.size(), 0, 4000);
        if (first.start != 0xfffffff0u || first.end != uint32_t(0xfffffff0u + 10000u))
            throw std::runtime_error("raw exposure rollover changed");
        data = pixels(0xfffffff0u + 33330u);
        auto second = parser.parse(data.data(), data.size(), 0, 4000);
        if (second.start != uint32_t(0xfffffff0u + 33330u) ||
            second.imu[0].device_time_us != first.imu[10].device_time_us)
            throw std::runtime_error("raw boundary sample changed");
        auto repeated = parser.parse(data.data(), data.size(), 0, 4000);
        if (repeated.start != second.start)
            throw std::runtime_error("repeated packet changed");
        scam::Parser fresh;
        auto reopened = fresh.parse(data.data(), data.size(), 0, 4000);
        if (reopened.start != second.start)
            throw std::runtime_error("parser history changed packet");
        data = pixels(100000);
        parser.parse(data.data(), data.size(), 0, 4000);
        auto conflict = pixels(133330, 2);
        auto changed = parser.parse(conflict.data(), conflict.size(), 0, 4000);
        if (changed.imu[0].acceleration_raw[0] != 2)
            throw std::runtime_error("boundary value was filtered");
        auto bad = pixels(133330);
        bad[(4 * 8 + 4) * 4000] = 0;
        rejects([&] { parser.parse(bad.data(), bad.size(), 0, 4000); });
        data = pixels(133330);
        parser.parse(data.data(), data.size(), 0,
                     4000); // structural failure does not affect the next packet
        data = pixels(100000);
        rejects([&] { parser.parse(data.data(), 100, 0, 4000); });
        rejects([&] { parser.parse(data.data(), data.size(), 0, 159); });
        rejects([&] { parser.parse(data.data(), data.size(), data.size(), 4000); });
        data[4 * 4000] = 0;
        rejects([&] { parser.parse(data.data(), data.size(), 0, 4000); });
        data = pixels(100000, 1, true);
        auto raw = parser.parse(data.data(), data.size(), 0, 4000);
        if (raw.imu[0].angular_velocity_raw[0] != INT16_MIN)
            throw std::runtime_error("raw count was filtered");
        const std::array<uint32_t, 11> times = {
            99999, 99999, 90000, 100002, 0, 0, 100001, 100000, 90001, 100000 + 0x80000000u, 99998};
        data = pixels(100000, 1, false, &times);
        raw = parser.parse(data.data(), data.size(), 0, 4000);
        for (size_t i = 0; i < times.size(); ++i)
            if (raw.imu[i].device_time_us != times[i])
                throw std::runtime_error("sample order/value changed");
        const std::array<uint32_t, 11> zeros{};
        data = pixels(100000, 1, false, &zeros);
        raw = parser.parse(data.data(), data.size(), 0, 4000);
        for (const auto &sample : raw.imu)
            if (sample.device_time_us != 0)
                throw std::runtime_error("zero clock was filtered");
        data = pixels(99900);
        raw = parser.parse(data.data(), data.size(), 0, 4000);
        if (raw.start != 99900)
            throw std::runtime_error("raw exposure regression changed");
        data = pixels(130000);
        raw = parser.parse(data.data(), data.size(), 0, 4000);
        if (raw.start != 130000 || raw.imu[0].device_time_us != 129000)
            throw std::runtime_error("previous packet changed raw delivery");
        // A single dark pixel outside the four mandatory prefix pixels cannot
        // become the bit-stream edge (the captured row760 regression).
        data = pixels(100000);
        auto *row = data.data() + 764 * 4000;
        std::copy_backward(row + 8, row + 130, row + 138);
        std::fill(row, row + 12, 255);
        row[6] = 219;
        row[12] = row[13] = 0;
        parser.parse(data.data(), data.size(), 0, 4000);
        data = pixels(100000);
        data[4 * 4000 + 2] = 219;
        rejects([&] {
            parser.parse(data.data(), data.size(), 0, 4000);
        }); // prefix itself remains invalid
        std::cout << "PASS SCAM parser raw rollover, packet independence, bounds, validation\n";
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
