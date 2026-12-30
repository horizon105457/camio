// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <rockchip-ioctl/rga.h>
#include <sys/ioctl.h>
#include "layout.hpp"
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <stdexcept>
#include <string>
#include <sys/stat.h>
#include <unistd.h>

// Pure request construction: exercised offline independently of device access.
inline rga_req scale_request(const ScaleLayout &layout, guint index, uint32_t y, uint32_t uv,
                             uint32_t output)
{
    const auto &region = layout.regions.at(index);
    rga_req r{};
    r.render_mode = bitblt_mode;
    r.handle_flag = 1;
    r.core = 0; // Let the multi-core driver choose a compatible engine.
    r.in_fence_fd = r.out_fence_fd = -1;
    r.src.yrgb_addr = y;
    r.src.uv_addr = layout.split ? uv : 0;
    r.dst.yrgb_addr = output;
    r.src.act_w = region.width;
    r.src.act_h = region.height;
    r.src.x_offset = region.source_x;
    r.src.y_offset = region.source_y;
    r.src.vir_w = layout.input_stride;
    r.src.vir_h = layout.input_rows;
    r.dst.act_w = region.output_width;
    r.dst.act_h = region.output_height;
    r.dst.x_offset = region.destination_x;
    r.dst.vir_w = layout.output_stride;
    r.dst.vir_h = layout.output_rows;
    // librga API format codes carry the driver value in the high byte.
    r.src.format = layout.packed ? (RK_FORMAT_YUYV_422 >> 8) : (RK_FORMAT_YCbCr_420_SP >> 8);
    r.dst.format = (RK_FORMAT_YCbCr_420_SP >> 8);
    r.src.rd_mode = r.dst.rd_mode = raster_mode;
    // im2d_type.h: IM_INTERP_AVERAGE (3) in both nibbles.
    constexpr uint8_t average = 3;
    r.scale_mode = (average << 4) | average;
    r.clip.xmin = region.destination_x;
    r.clip.xmax = region.destination_x + region.output_width - 1;
    r.clip.ymax = region.output_height - 1;
    r.cosa = 65536;
    return r;
}

// Matching Rockchip RGA 1.3.13 ABI. A synchronous job owns all input/output
// buffers until ioctl returns. Imported handles are reused for the pool lifetime.
class NativeRga
{
    struct Import {
        uint32_t handle;
        int fd;
    };
    int device_ = -1;
    std::map<std::pair<dev_t, ino_t>, Import> imports_;
    static std::runtime_error error(const char *what)
    {
        return std::runtime_error(std::string(what) + ": " + std::strerror(errno));
    }
    uint32_t import(int fd, size_t minimum)
    {
        struct stat st {
        };
        if (fstat(fd, &st) < 0)
            throw error("DMA-BUF stat");
        if (st.st_size < 0 || static_cast<uint64_t>(st.st_size) < minimum ||
            static_cast<uint64_t>(st.st_size) > UINT32_MAX)
            throw std::runtime_error("DMA-BUF extent outside admitted ABI");
        const auto key = std::make_pair(st.st_dev, st.st_ino);
        auto found = imports_.find(key);
        if (found != imports_.end())
            return found->second.handle;
        if (imports_.size() >= 96)
            throw std::runtime_error(
                "RGA import pool exceeded 96 objects; renegotiate before replacing pools");
        int owned = fcntl(fd, F_DUPFD_CLOEXEC, 0);
        if (owned < 0)
            throw error("DMA-BUF duplicate");
        rga_external_buffer e{};
        e.memory = owned;
        e.type = RGA_DMA_BUFFER;
        e.memory_info.size = static_cast<uint32_t>(st.st_size);
        rga_buffer_pool pool{};
        pool.buffers = reinterpret_cast<uint64_t>(&e);
        pool.size = 1;
        if (ioctl(device_, RGA_IOC_IMPORT_BUFFER, &pool) < 0 || !e.handle) {
            const auto failure = error("RGA import");
            close(owned);
            throw failure;
        }
        try {
            imports_.emplace(key, Import{e.handle, owned});
        } catch (...) {
            ioctl(device_, RGA_IOC_RELEASE_BUFFER, &pool);
            close(owned);
            throw;
        }
        return e.handle;
    }

  public:
    NativeRga()
    {
        static_assert(sizeof(rga_req) == 504, "RGA request ABI mismatch");
        static_assert(sizeof(rga_external_buffer) == 288, "RGA import ABI mismatch");
        device_ = open("/dev/rga", O_RDWR | O_CLOEXEC);
        if (device_ < 0)
            throw error("RGA open");
        rga_version_t version{};
        if (ioctl(device_, RGA_IOC_GET_DRVIER_VERSION, &version) < 0 || version.major != 1 ||
            version.minor != 3 || version.revision != 13) {
            close(device_);
            device_ = -1;
            throw std::runtime_error("RGA driver must match validated 1.3.13 ABI");
        }
    }
    NativeRga(const NativeRga &) = delete;
    NativeRga &operator=(const NativeRga &) = delete;
    ~NativeRga()
    {
        for (const auto &entry : imports_) {
            rga_external_buffer e{};
            e.handle = entry.second.handle;
            rga_buffer_pool pool{};
            pool.buffers = reinterpret_cast<uint64_t>(&e);
            pool.size = 1;
            ioctl(device_, RGA_IOC_RELEASE_BUFFER, &pool);
            close(entry.second.fd);
        }
        if (device_ >= 0)
            close(device_); // Native session teardown also releases handles.
    }
    void scale(const ScaleLayout &layout)
    {
        const size_t plane_size = size_t(layout.input_stride) * layout.input_rows;
        const size_t bytes =
            layout.packed ? 2 * plane_size : (layout.split ? plane_size : plane_size * 3 / 2);
        const auto y = import(layout.y_fd, bytes);
        const auto uv = layout.split ? import(layout.uv_fd, plane_size / 2) : 0;
        const auto output =
            import(layout.output_fd, size_t(layout.output_stride) * layout.output_rows * 3 / 2);
        if (output == y || (layout.split && output == uv))
            throw std::runtime_error("RGA output must not alias the published input allocation");
        for (guint i = 0; i < layout.count; ++i) {
            auto r = scale_request(layout, i, y, uv, output);
            if (ioctl(device_, RGA_BLIT_SYNC, &r) < 0)
                throw error("RGA synchronous scale");
        }
    }
};
