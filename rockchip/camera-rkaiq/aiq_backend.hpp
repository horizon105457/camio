#pragma once
#include "config.hpp"
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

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
struct AiqMetadataLayout {
    unsigned params_bytes = 0, statistics_bytes = 0;
};
struct ExposureLimits {
    double minimum_time_us = 0, maximum_time_us = 0, minimum_gain = 0, maximum_gain = 0;
};
struct Exposure {
    double time_us = 0, gain = 0;
};
// Internal semantic boundary inside the RK prerequisite: no vendor context,
// enum or structure escapes it.
class AiqBackend
{
  public:
    virtual ~AiqBackend() = default;
    virtual AiqMetadataLayout metadata_layout() const { return {}; }
    virtual std::string bound_sensor(const std::string &device) = 0;
    virtual void start(const Config &config) = 0;
    virtual void stop() noexcept = 0;
    virtual bool active() const = 0;
    virtual AiqMode mode(bool white_balance) const = 0;
    virtual bool temperature(unsigned &kelvin) const = 0;
    virtual ExposureLimits exposure_limits() const = 0;
    virtual Exposure exposure() const = 0;
    virtual void manual_exposure(double time_us, double gain) = 0;
    virtual void automatic(bool white_balance) = 0;
    virtual void manual_white_balance(unsigned kelvin) = 0;
};
std::string system_aiq_compatible();
std::string select_aiq_backend(const std::string &request, const std::string &compatible);
std::unique_ptr<AiqBackend> make_aiq_backend(const std::string &request,
                                             const std::string &compatible);
} // namespace camera
