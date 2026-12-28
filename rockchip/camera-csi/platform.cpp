#include "platform.hpp"
#include "platform.h"
#include <dlfcn.h>
#include <filesystem>
#include <cmath>

namespace camera
{
namespace
{
RkrobotCameraPlatformConfig options(const Config &c)
{
    return {c.aiq_backend.c_str(),
            c.sensor_entity.c_str(),
            c.capture_entity.c_str(),
            c.media_bus_info.c_str(),
            c.device.c_str(),
            c.iq_directory.c_str(),
            c.iq_file.c_str(),
            c.width,
            c.height,
            c.fps_n,
            c.fps_d,
            c.sensor_width,
            c.sensor_height};
}
void checked(gboolean result, GError *error)
{
    if (result && !error)
        return;
    const bool partial = error && error->code == RKROBOT_PLATFORM_PARTIAL;
    const int code = error ? error->code : RKROBOT_PLATFORM_FAILURE;
    std::string message = error ? error->message : "camera platform failed without an error";
    g_clear_error(&error);
    const char *name = partial                                  ? "PartialApply"
                       : code == RKROBOT_PLATFORM_NOT_SUPPORTED ? "NotSupported"
                       : code == RKROBOT_PLATFORM_OUT_OF_RANGE  ? "OutOfRange"
                                                                : "BackendFailure";
    throw ControlError(name, message, partial);
}
class Platform final : public AiqBackend
{
    void *library = nullptr, *state = nullptr;
    const RkrobotCameraPlatformV2 *api = nullptr;

  public:
    explicit Platform(const char *path)
    {
        library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
        if (!library)
            throw std::runtime_error(std::string("cannot load camera platform: ") + dlerror());
        try {
            auto entry = reinterpret_cast<decltype(&rkrobot_camera_platform_get_v2)>(
                dlsym(library, "rkrobot_camera_platform_get_v2"));
            if (!entry)
                throw std::runtime_error(
                    "camera platform lacks the v2 C entry point; upgrade the paired prerequisite");
            api = entry();
            if (!api || api->abi_version != RKROBOT_CAMERA_PLATFORM_ABI ||
                api->struct_size < sizeof(*api) || !api->create || !api->destroy ||
                !api->discover || !api->start || !api->stop || !api->mode || !api->temperature ||
                !api->automatic || !api->manual_white_balance || !api->exposure_limits ||
                !api->exposure || !api->manual_exposure)
                throw std::runtime_error("camera platform ABI or required operations mismatch");
            const auto &wb = api->white_balance;
            if ((wb.minimum || wb.maximum || wb.step) &&
                (!wb.minimum || wb.minimum > wb.maximum || !wb.step))
                throw std::runtime_error("camera platform returned an invalid white balance range");
            GError *error = nullptr;
            state = api->create(&error);
            checked(state != nullptr, error);
        } catch (...) {
            if (state && api)
                api->destroy(state);
            dlclose(library);
            throw;
        }
    }
    ~Platform() override
    {
        api->destroy(state);
        dlclose(library);
    }
    void discover(const Config &c, std::vector<CaptureCandidate> &candidates) override
    {
        auto config = options(c);
        std::vector<CaptureCandidate> discovered;
        auto emit = [](const RkrobotCameraPlatformCandidate *p, void *cookie,
                       GError **error) -> gboolean {
            try {
                if (!p || !p->device || !p->sensor_entity || !p->capture_entity ||
                    !p->media_bus_info)
                    throw std::runtime_error("incomplete camera platform candidate");
                static_cast<std::vector<CaptureCandidate> *>(cookie)->push_back(
                    {"csi", p->device, p->sensor_entity, p->capture_entity, p->media_bus_info});
                return TRUE;
            } catch (const std::exception &e) {
                g_set_error_literal(error, g_quark_from_static_string("rkrobot-camera-platform"),
                                    RKROBOT_PLATFORM_FAILURE, e.what());
                return FALSE;
            }
        };
        GError *error = nullptr;
        gboolean ok = api->discover(state, &config, emit, &discovered, &error);
        checked(ok, error); // Never retain partial candidates after a provider failure.
        candidates.insert(candidates.end(), discovered.begin(), discovered.end());
    }
    void start(Config &c) override
    {
        auto config = options(c);
        uint32_t width = 0, height = 0;
        GError *error = nullptr;
        gboolean ok = api->start(state, &config, &width, &height, &error);
        checked(ok, error);
        c.sensor_width = width;
        c.sensor_height = height;
    }
    void stop() noexcept override { api->stop(state); }
    AiqMode mode(bool wb) const override
    {
        int32_t value = 0;
        GError *error = nullptr;
        gboolean ok = api->mode(state, wb, &value, &error);
        checked(ok, error);
        if (value < 0 || value > 2)
            throw ControlError("BackendFailure", "camera platform returned an invalid mode");
        return static_cast<AiqMode>(value);
    }
    bool temperature(unsigned &kelvin) const override { return api->temperature(state, &kelvin); }
    WhiteBalanceRange white_balance_range() const override
    {
        const auto &wb = api->white_balance;
        return {wb.minimum, wb.maximum, wb.step};
    }
    ExposureLimits exposure_limits() const override
    {
        ExposureLimits value{};
        GError *error = nullptr;
        gboolean ok = api->exposure_limits(state, &value, &error);
        checked(ok, error);
        if (!value.minimum_time_us && !value.maximum_time_us && !value.minimum_gain &&
            !value.maximum_gain)
            return {};
        if (!std::isfinite(value.minimum_time_us) || !std::isfinite(value.maximum_time_us) ||
            !std::isfinite(value.minimum_gain) || !std::isfinite(value.maximum_gain) ||
            value.minimum_time_us <= 0 || value.maximum_time_us < value.minimum_time_us ||
            value.minimum_gain <= 0 || value.maximum_gain < value.minimum_gain)
            throw ControlError("BackendFailure",
                               "camera platform returned invalid exposure limits");
        return value;
    }
    Exposure exposure() const override
    {
        Exposure value{};
        GError *error = nullptr;
        gboolean ok = api->exposure(state, &value, &error);
        checked(ok, error);
        if (!value.time_us && !value.gain)
            return {};
        if (!std::isfinite(value.time_us) || !std::isfinite(value.gain) || value.time_us <= 0 ||
            value.gain <= 0)
            throw ControlError("BackendFailure",
                               "camera platform returned invalid exposure result");
        return value;
    }
    void manual_exposure(double time_us, double gain) override
    {
        GError *error = nullptr;
        gboolean ok = api->manual_exposure(state, time_us, gain, &error);
        checked(ok, error);
    }
    void automatic(bool wb) override
    {
        GError *error = nullptr;
        gboolean ok = api->automatic(state, wb, &error);
        checked(ok, error);
    }
    void manual_white_balance(unsigned kelvin) override
    {
        GError *error = nullptr;
        gboolean ok = api->manual_white_balance(state, kelvin, &error);
        checked(ok, error);
    }
};
} // namespace
std::unique_ptr<AiqBackend> make_camera_platform(bool optional, const char *path)
{
    if (!std::filesystem::exists(path) && !std::filesystem::is_symlink(path)) {
        if (optional)
            return {};
        throw std::runtime_error("CSI camera platform prerequisite is not installed");
    }
    return std::make_unique<Platform>(path);
}
} // namespace camera
