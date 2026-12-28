// Plain C SPI fixture. No vendor SDK, device, pixel path or production fallback.
#include "../platform.h"
#include <cstring>
#ifndef FIXTURE_ABI
#define FIXTURE_ABI RKROBOT_CAMERA_PLATFORM_ABI
#endif
namespace
{
struct State {
    bool active = false;
};
unsigned counts[4]{};
int failure = 0;
void *create(GError **)
{
    ++counts[0];
    return new State;
}
void destroy(void *state)
{
    ++counts[1];
    delete static_cast<State *>(state);
}
gboolean discover(void *, const RkrobotCameraPlatformConfig *, RkrobotCameraPlatformEmit emit,
                  void *cookie, GError **error)
{
    char node[] = "/dev/video41";
    RkrobotCameraPlatformCandidate candidate{node, "fixture-sensor", "capture", "fixture-bus"};
    if (!emit(&candidate, cookie, error))
        return FALSE;
    node[5] = 'X'; // The client must have copied the call-scoped value already.
    if (failure == 2) {
        g_set_error_literal(error, g_quark_from_string("fixture"), RKROBOT_PLATFORM_FAILURE,
                            "partial discovery failed");
        return FALSE;
    }
    return TRUE;
}
gboolean start(void *state, const RkrobotCameraPlatformConfig *c, uint32_t *w, uint32_t *h,
               GError **)
{
    if (std::strcmp(c->sensor_entity, "fixture-sensor") ||
        std::strcmp(c->backend, "opaque-provider"))
        return FALSE;
    static_cast<State *>(state)->active = true;
    ++counts[2];
    *w = 4224;
    *h = 3136;
    return TRUE;
}
void stop(void *state)
{
    if (static_cast<State *>(state)->active) {
        ++counts[3];
        static_cast<State *>(state)->active = false;
    }
}
gboolean mode(void *, gboolean, int32_t *value, GError **)
{
    *value = 1;
    return TRUE;
}
gboolean temperature(void *, uint32_t *value)
{
    *value = 4500;
    return TRUE;
}
gboolean automatic(void *, gboolean, GError **error)
{
    if (failure != 3)
        return TRUE;
    g_set_error_literal(error, g_quark_from_string("fixture"), RKROBOT_PLATFORM_FAILURE,
                        "native auto failed");
    return FALSE;
}
gboolean manual(void *, uint32_t, GError **error)
{
    g_set_error_literal(error, g_quark_from_string("fixture"), RKROBOT_PLATFORM_PARTIAL,
                        "native WB partially applied");
    return FALSE;
}
gboolean exposure_limits(void *, RkrobotCameraPlatformExposureLimits *value, GError **)
{
    *value = {100, 30000, 1, 8};
    return TRUE;
}
gboolean exposure(void *, RkrobotCameraPlatformExposure *value, GError **)
{
    *value = {1000, 2};
    return TRUE;
}
gboolean manual_exposure(void *, double, double, GError **error)
{
    if (failure == 4 || failure == 5) {
        g_set_error_literal(error, g_quark_from_string("fixture"),
                            failure == 4 ? RKROBOT_PLATFORM_OUT_OF_RANGE
                                         : RKROBOT_PLATFORM_NOT_SUPPORTED,
                            "native AE refused request");
        return FALSE;
    }
    return TRUE;
}
const RkrobotCameraPlatformV2 api{FIXTURE_ABI,
                                  sizeof(RkrobotCameraPlatformV2),
                                  create,
                                  destroy,
                                  discover,
                                  start,
                                  stop,
                                  mode,
                                  temperature,
                                  automatic,
                                  manual,
                                  {3000, 7000, 100},
                                  exposure_limits,
                                  exposure,
                                  manual_exposure};
} // namespace
extern "C" void fixture_reset(int value)
{
    failure = value;
    for (auto &n : counts)
        n = 0;
}
extern "C" unsigned fixture_count(int value) { return counts[value]; }
extern "C" const RkrobotCameraPlatformV2 *rkrobot_camera_platform_get_v2() { return &api; }
