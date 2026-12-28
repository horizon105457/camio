#pragma once
// Included only by separate ISP translation units, each with its own exact
// vendor headers. No vendor type reaches core controls or capture selection.
#include "aiq_backend.hpp"
#include <uAPI2/rk_aiq_user_api2_sysctl.h>
#include <uAPI2/rk_aiq_user_api2_imgproc.h>
#include <uAPI2/rk_aiq_user_api2_ae.h>
#include <dlfcn.h>
#include <algorithm>
#include <cmath>

#if USE_NEWSTRUCT
#error This adapter requires the selected SDK legacy AE attribute ABI
#endif

namespace camera
{
namespace
{
void check(XCamReturn result, const char *operation, bool partial = false)
{
    if (result != XCAM_RETURN_NO_ERROR)
        throw ControlError(partial ? "PartialApply" : "BackendFailure",
                           std::string("RKAIQ rejected ") + operation, partial);
}
class Library
{
    void *handle;

  public:
    explicit Library(const char *path) : handle(dlopen(path, RTLD_NOW | RTLD_LOCAL))
    {
        if (!handle) {
            const char *error = dlerror();
            throw std::runtime_error(std::string("cannot load selected RKAIQ library: ") +
                                     (error ? error : "unknown loader error"));
        }
    }
    ~Library() { dlclose(handle); }
    Library(const Library &) = delete;
    Library &operator=(const Library &) = delete;
    template <typename Function> Function symbol(const char *name)
    {
        dlerror();
        void *address = dlsym(handle, name);
        const char *error = dlerror();
        if (error || !address)
            throw std::runtime_error(std::string("selected RKAIQ library lacks ") + name);
        return reinterpret_cast<Function>(address); // POSIX, exact official declaration type.
    }
};
class NativeAiq final : public AiqBackend
{
    Library library;
    AiqMetadataLayout layout;
#define SDK_FUNCTION(member, name) decltype(&name) member = library.symbol<decltype(&name)>(#name)
    SDK_FUNCTION(pre_init, rk_aiq_uapi2_sysctl_preInit);
    SDK_FUNCTION(init, rk_aiq_uapi2_sysctl_init);
    SDK_FUNCTION(prepare, rk_aiq_uapi2_sysctl_prepare);
    SDK_FUNCTION(run, rk_aiq_uapi2_sysctl_start);
    SDK_FUNCTION(halt, rk_aiq_uapi2_sysctl_stop);
    SDK_FUNCTION(deinit, rk_aiq_uapi2_sysctl_deinit);
    SDK_FUNCTION(sensor, rk_aiq_uapi2_sysctl_getBindedSnsEntNmByVd);
    SDK_FUNCTION(get_exp, rk_aiq_uapi2_getExpMode);
    SDK_FUNCTION(set_exp, rk_aiq_uapi2_setExpMode);
    SDK_FUNCTION(get_wb, rk_aiq_uapi2_getWBMode);
    SDK_FUNCTION(set_wb, rk_aiq_uapi2_setWBMode);
    SDK_FUNCTION(get_ct, rk_aiq_uapi2_getWBCT);
    SDK_FUNCTION(set_ct, rk_aiq_uapi2_setMWBCT);
    SDK_FUNCTION(get_ae, rk_aiq_user_api2_ae_getExpSwAttr);
    SDK_FUNCTION(set_ae, rk_aiq_user_api2_ae_setExpSwAttr);
    SDK_FUNCTION(query_ae, rk_aiq_user_api2_ae_queryExpResInfo);
#undef SDK_FUNCTION
    rk_aiq_sys_ctx_t *context = nullptr;
    bool started = false;
    const bool native_ae;
    double configured_fps = 0;
    Uapi_ExpSwAttrV2_t attributes() const
    {
        Uapi_ExpSwAttrV2_t value{};
        value.sync.sync_mode = RK_AIQ_UAPI_MODE_SYNC;
        check(get_ae(context, &value), "get active AE attributes");
        return value;
    }
    Uapi_ExpQueryInfo_t query() const
    {
        Uapi_ExpQueryInfo_t value{};
        check(query_ae(context, &value), "query native exposure result");
        return value;
    }
    ExposureLimits limits(const Uapi_ExpQueryInfo_t &q) const
    {
        const auto &r = q.LinAeInfo.LinAeRange;
        auto valid = [](double lo, double hi) {
            return std::isfinite(lo) && std::isfinite(hi) && lo > 0 && hi >= lo;
        };
        if (!started || !std::isfinite(configured_fps) || configured_fps <= 0 ||
            !std::isfinite(q.Fps) || q.Fps <= 0 ||
            !valid(r.stExpTimeRange.Min, r.stExpTimeRange.Max) ||
            !valid(r.stGainRange.Min, r.stGainRange.Max) ||
            !valid(r.stIspDGainRange.Min, r.stIspDGainRange.Max) || r.stIspDGainRange.Min > 1 ||
            r.stIspDGainRange.Max < 1)
            return {};
        // Use native effective limits, with an additional configured frame
        // budget. Do not derive sensor line timing/steps from HBLANK or caps.
        ExposureLimits result{r.stExpTimeRange.Min * 1e6,
                              std::min(r.stExpTimeRange.Max * 1e6, 1e6 / configured_fps),
                              r.stGainRange.Min, r.stGainRange.Max};
        return result.maximum_time_us >= result.minimum_time_us ? result : ExposureLimits{};
    }
    void submit(Uapi_ExpSwAttrV2_t value)
    {
        value.sync.sync_mode = RK_AIQ_UAPI_MODE_SYNC;
        value.Enable = 1;
        value.stAuto.stFrmRate.isFpsFix = true;
        value.stAuto.stFrmRate.FpsValue = configured_fps;
        // A mutator failure cannot prove that nothing was applied.
        check(set_ae(context, value), "set native AE attributes", true);
        try {
            const auto active = attributes();
            if (!active.sync.done || active.AecOpType != value.AecOpType || !active.Enable ||
                !active.stAuto.stFrmRate.isFpsFix ||
                active.stAuto.stFrmRate.FpsValue != value.stAuto.stFrmRate.FpsValue)
                throw ControlError("BackendFailure",
                                   "native AE attributes are not confirmed active");
            if (value.AecOpType == RK_AIQ_OP_MODE_MANUAL) {
                const auto &m = active.stManual.LinearAE;
                if (!m.ManualTimeEn || !m.ManualGainEn || !m.ManualIspDgainEn ||
                    m.IspDGainValue != 1.0f || m.TimeValue != value.stManual.LinearAE.TimeValue ||
                    m.GainValue != value.stManual.LinearAE.GainValue)
                    throw ControlError("BackendFailure",
                                       "native manual AE policy is not confirmed active");
            }
        } catch (const ControlError &e) {
            throw ControlError("PartialApply", e.what(), true);
        }
    }

  public:
    explicit NativeAiq(const char *path, AiqMetadataLayout metadata = {}, bool use_native_ae = true)
        : library(path), layout(metadata), native_ae(use_native_ae)
    {
    }
    ~NativeAiq() override { stop(); }
    AiqMetadataLayout metadata_layout() const override { return layout; }
    std::string bound_sensor(const std::string &device) override
    {
        const char *name = sensor(device.c_str());
        return name ? name : "";
    }
    void start(const Config &config) override
    {
        if (context)
            throw std::runtime_error("RKAIQ context already initialized");
        if (!config.iq_file.empty()) {
            const std::string path = config.iq_directory + "/" + config.iq_file;
            if (!g_file_test(path.c_str(), G_FILE_TEST_IS_REGULAR))
                throw std::runtime_error("selected reference IQ file is absent");
            check(pre_init(config.sensor_entity.c_str(), RK_AIQ_WORKING_MODE_NORMAL,
                           config.iq_file.c_str()),
                  "preInit reference IQ");
        }
        context = init(config.sensor_entity.c_str(), config.iq_directory.c_str(), nullptr, nullptr);
        if (!context)
            throw std::runtime_error("RKAIQ init failed");
        try {
            check(prepare(context, config.sensor_width, config.sensor_height,
                          RK_AIQ_WORKING_MODE_NORMAL),
                  "prepare");
            check(run(context), "start");
            started = true;
            configured_fps = config.fps_d ? static_cast<double>(config.fps_n) / config.fps_d : 0;
        } catch (...) {
            stop();
            throw;
        }
    }
    void stop() noexcept override
    {
        if (!context)
            return;
        if (started && halt(context, false) != XCAM_RETURN_NO_ERROR)
            g_warning("RKAIQ stop failed");
        deinit(context);
        context = nullptr;
        started = false;
        configured_fps = 0;
    }
    bool active() const override { return started; }
    AiqMode mode(bool wb) const override
    {
        if (!wb && native_ae) {
            const auto a = attributes();
            if (!a.Enable)
                return AiqMode::Unknown;
            return a.AecOpType == RK_AIQ_OP_MODE_AUTO     ? AiqMode::Automatic
                   : a.AecOpType == RK_AIQ_OP_MODE_MANUAL ? AiqMode::Manual
                                                          : AiqMode::Unknown;
        }
        opMode_t value = OP_INVAL;
        check(wb ? get_wb(context, &value) : get_exp(context, &value), "get control mode");
        return value == OP_AUTO     ? AiqMode::Automatic
               : value == OP_MANUAL ? AiqMode::Manual
                                    : AiqMode::Unknown;
    }
    bool temperature(unsigned &kelvin) const override
    {
        return get_ct(context, &kelvin) == XCAM_RETURN_NO_ERROR;
    }
    ExposureLimits exposure_limits() const override
    {
        return native_ae ? limits(query()) : ExposureLimits{};
    }
    Exposure exposure() const override
    {
        if (!native_ae)
            return {};
        const auto q = query();
        const auto &r = q.LinAeInfo.LinearExp;
        if (!std::isfinite(r.integration_time) || r.integration_time <= 0 ||
            !std::isfinite(r.analog_gain) || r.analog_gain <= 0)
            return {};
        return {r.integration_time * 1e6, r.analog_gain};
    }
    void manual_exposure(double time_us, double gain) override
    {
        if (!native_ae)
            throw ControlError("NotSupported",
                               "manual exposure is not qualified for this SDK route");
        const auto range = exposure_limits();
        if (!range.maximum_time_us)
            throw ControlError("NotSupported",
                               "native AE has no usable fixed-FPS exposure range yet");
        const float seconds = time_us / 1e6, multiplier = gain;
        if (!std::isfinite(time_us) || !std::isfinite(gain) || !std::isfinite(seconds) ||
            !std::isfinite(multiplier) || time_us < range.minimum_time_us ||
            time_us > range.maximum_time_us || gain < range.minimum_gain ||
            gain > range.maximum_gain || seconds * 1e6 < range.minimum_time_us ||
            seconds * 1e6 > range.maximum_time_us || multiplier < range.minimum_gain ||
            multiplier > range.maximum_gain)
            throw ControlError("OutOfRange",
                               "exposure outside native AE range or configured frame budget");
        auto a = attributes();
        a.AecOpType = RK_AIQ_OP_MODE_MANUAL;
        auto &m = a.stManual.LinearAE;
        m.ManualTimeEn = m.ManualGainEn = m.ManualIspDgainEn = true;
        m.TimeValue = seconds;
        m.GainValue = multiplier;
        m.IspDGainValue = 1.0f;
        submit(a);
    }
    void automatic(bool wb) override
    {
        if (!wb && native_ae) {
            if (configured_fps <= 0)
                throw ControlError("NotSupported", "configured frame rate is unavailable");
            auto a = attributes();
            a.AecOpType = RK_AIQ_OP_MODE_AUTO;
            submit(a);
            return;
        }
        check(wb ? set_wb(context, OP_AUTO) : set_exp(context, OP_AUTO), "automatic mode");
        opMode_t active = OP_INVAL;
        if ((wb ? get_wb(context, &active) : get_exp(context, &active)) != XCAM_RETURN_NO_ERROR ||
            active != OP_AUTO)
            throw ControlError("PartialApply", "automatic mode did not read back", true);
    }
    void manual_white_balance(unsigned kelvin) override
    {
        check(set_wb(context, OP_MANUAL), "manual WB mode");
        check(set_ct(context, kelvin), "manual WB temperature", true);
        opMode_t active_mode = OP_INVAL;
        unsigned active_temperature = 0;
        if (get_wb(context, &active_mode) != XCAM_RETURN_NO_ERROR || active_mode != OP_MANUAL ||
            !temperature(active_temperature) || active_temperature != kelvin)
            throw ControlError("PartialApply", "manual WB settings did not read back", true);
    }
};
} // namespace
} // namespace camera
