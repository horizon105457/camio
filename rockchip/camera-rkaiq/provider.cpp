#include "platform.h"
#include "devices.hpp"
#include <exception>

namespace
{
struct State {
    std::unique_ptr<camera::AiqBackend> backend;
};
camera::Config config(const RkrobotCameraPlatformConfig &c)
{
    camera::Config result;
    result.aiq_backend = c.backend;
    result.sensor_entity = c.sensor_entity;
    result.capture_entity = c.capture_entity;
    result.media_bus_info = c.media_bus_info;
    result.device = c.device;
    if (*c.iq_directory)
        result.iq_directory = c.iq_directory;
    result.iq_file = c.iq_file;
    result.width = c.width;
    result.height = c.height;
    result.fps_n = c.fps_n;
    result.fps_d = c.fps_d;
    result.sensor_width = c.sensor_width;
    result.sensor_height = c.sensor_height;
    return result;
}
template <typename F> gboolean run(GError **error, F call) noexcept
{
    try {
        call();
        return TRUE;
    } catch (const camera::ControlError &e) {
        g_set_error_literal(error, g_quark_from_string("rkrobot-camera-platform"),
                            e.partial                  ? RKROBOT_PLATFORM_PARTIAL
                            : e.name == "NotSupported" ? RKROBOT_PLATFORM_NOT_SUPPORTED
                            : e.name == "OutOfRange"   ? RKROBOT_PLATFORM_OUT_OF_RANGE
                                                       : RKROBOT_PLATFORM_FAILURE,
                            e.what());
    } catch (const std::exception &e) {
        g_set_error_literal(error, g_quark_from_string("rkrobot-camera-platform"),
                            RKROBOT_PLATFORM_FAILURE, e.what());
    } catch (...) {
        g_set_error_literal(error, g_quark_from_string("rkrobot-camera-platform"),
                            RKROBOT_PLATFORM_FAILURE, "unknown RKAIQ backend failure");
    }
    return FALSE;
}
void *create(GError **error) noexcept
{
    State *state = nullptr;
    run(error, [&] { state = new State; });
    return state;
}
void destroy(void *state) noexcept { delete static_cast<State *>(state); }
gboolean discover(void *state, const RkrobotCameraPlatformConfig *input,
                  RkrobotCameraPlatformEmit emit, void *cookie, GError **error) noexcept
{
    gboolean delivered = TRUE;
    gboolean ok = run(error, [&] {
        auto candidates =
            camera::discover_csi(config(*input), static_cast<State *>(state)->backend);
        for (const auto &candidate : candidates) {
            const RkrobotCameraPlatformCandidate item{
                candidate.device.c_str(), candidate.sensor_entity.c_str(),
                candidate.capture_entity.c_str(), candidate.media_bus_info.c_str()};
            if (!emit(&item, cookie, error)) {
                delivered = FALSE;
                return;
            }
        }
    });
    return ok && delivered;
}
gboolean start(void *state, const RkrobotCameraPlatformConfig *input, uint32_t *width,
               uint32_t *height, GError **error) noexcept
{
    return run(error, [&] {
        auto c = config(*input);
        auto &backend = static_cast<State *>(state)->backend;
        if (!backend)
            backend = camera::make_aiq_backend(c.aiq_backend, camera::system_aiq_compatible());
        camera::verify_sensor_mode(c);
        backend->start(c);
        *width = c.sensor_width;
        *height = c.sensor_height;
    });
}
void stop(void *state) noexcept
{
    auto &backend = static_cast<State *>(state)->backend;
    if (backend)
        backend->stop();
}
gboolean mode(void *state, gboolean wb, int32_t *value, GError **error) noexcept
{
    return run(error, [&] {
        auto &backend = static_cast<State *>(state)->backend;
        if (!backend || !backend->active())
            throw std::runtime_error("RKAIQ context is not active");
        *value = static_cast<int32_t>(backend->mode(wb));
    });
}
gboolean temperature(void *state, uint32_t *value) noexcept
{
    try {
        auto &backend = static_cast<State *>(state)->backend;
        return backend && backend->active() && backend->temperature(*value);
    } catch (...) {
        return FALSE;
    }
}
gboolean automatic(void *state, gboolean wb, GError **error) noexcept
{
    return run(error, [&] {
        auto &backend = static_cast<State *>(state)->backend;
        if (!backend || !backend->active())
            throw std::runtime_error("RKAIQ context is not active");
        backend->automatic(wb);
    });
}
gboolean manual_white_balance(void *state, uint32_t value, GError **error) noexcept
{
    return run(error, [&] {
        auto &backend = static_cast<State *>(state)->backend;
        if (!backend || !backend->active())
            throw std::runtime_error("RKAIQ context is not active");
        backend->manual_white_balance(value);
    });
}
camera::AiqBackend &active_backend(void *state)
{
    auto &backend = static_cast<State *>(state)->backend;
    if (!backend || !backend->active())
        throw std::runtime_error("RKAIQ context is not active");
    return *backend;
}
gboolean exposure_limits(void *state, RkrobotCameraPlatformExposureLimits *value,
                         GError **error) noexcept
{
    return run(error, [&] {
        const auto limits = active_backend(state).exposure_limits();
        *value = {limits.minimum_time_us, limits.maximum_time_us, limits.minimum_gain,
                  limits.maximum_gain};
    });
}
gboolean exposure(void *state, RkrobotCameraPlatformExposure *value, GError **error) noexcept
{
    return run(error, [&] {
        const auto reported = active_backend(state).exposure();
        *value = {reported.time_us, reported.gain};
    });
}
gboolean manual_exposure(void *state, double time_us, double gain, GError **error) noexcept
{
    return run(error, [&] { active_backend(state).manual_exposure(time_us, gain); });
}
const RkrobotCameraPlatformV2 api{RKROBOT_CAMERA_PLATFORM_ABI,
                                  sizeof(RkrobotCameraPlatformV2),
                                  create,
                                  destroy,
                                  discover,
                                  start,
                                  stop,
                                  mode,
                                  temperature,
                                  automatic,
                                  manual_white_balance,
                                  {2800, 7500, 1},
                                  exposure_limits,
                                  exposure,
                                  manual_exposure};
} // namespace
extern "C" __attribute__((visibility("default"))) const RkrobotCameraPlatformV2 *
rkrobot_camera_platform_get_v2()
{
    return &api;
}
