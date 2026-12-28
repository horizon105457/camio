#pragma once
#include "config.hpp"
#include "platform.h"
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#ifndef CAMERA_PLATFORM_PATH
#define CAMERA_PLATFORM_PATH "/usr/lib/aarch64-linux-gnu/camio/platform.so"
#endif
namespace camera
{
struct ControlError : std::runtime_error {
    std::string name;
    bool partial;
    ControlError(std::string n, std::string message, bool p = false)
        : std::runtime_error(message), name(std::move(n)), partial(p)
    {
    }
};
enum class AiqMode { Unknown, Automatic, Manual };
struct WhiteBalanceRange {
    unsigned minimum, maximum, step;
};
using ExposureLimits = RkrobotCameraPlatformExposureLimits;
using Exposure = RkrobotCameraPlatformExposure;
struct CaptureCandidate {
    std::string source, device, sensor_entity, capture_entity, media_bus_info;
};
// Internal C++ seam; independently packaged providers use platform.h only.
class AiqBackend
{
  public:
    virtual ~AiqBackend() = default;
    virtual void discover(const Config &, std::vector<CaptureCandidate> &) = 0;
    virtual void start(Config &) = 0;
    virtual void stop() noexcept = 0;
    virtual AiqMode mode(bool white_balance) const = 0;
    virtual bool temperature(unsigned &kelvin) const = 0;
    virtual WhiteBalanceRange white_balance_range() const = 0;
    virtual ExposureLimits exposure_limits() const = 0;
    virtual Exposure exposure() const = 0;
    virtual void manual_exposure(double time_us, double gain) = 0;
    virtual void automatic(bool white_balance) = 0;
    virtual void manual_white_balance(unsigned kelvin) = 0;
};
std::unique_ptr<AiqBackend> make_camera_platform(bool optional = false,
                                                 const char *path = CAMERA_PLATFORM_PATH);
} // namespace camera
