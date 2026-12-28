// Compiled only as a service-tests shared object against the admitted headers.
#include <uAPI2/rk_aiq_user_api2_sysctl.h>
#include <uAPI2/rk_aiq_user_api2_imgproc.h>
#include <uAPI2/rk_aiq_user_api2_ae.h>
#include <cmath>
static unsigned counts[11]{};
static int failure;
static char opaque_context;
static Uapi_ExpSwAttrV2_t attributes;
static Uapi_ExpQueryInfo_t result;
extern "C" void fixture_reset(int fail)
{
    for (auto &value : counts)
        value = 0;
    failure = fail;
    attributes = {};
    result = {};
    attributes.Enable = 1;
    attributes.AecOpType = RK_AIQ_OP_MODE_AUTO;
    attributes.AecRunInterval = 3;
    attributes.stAuto.BlackDelay = 7;
    attributes.stAuto.stAntiFlicker.enable = true;
    result.Fps = 30;
    result.LinePeriodsPerField = 3200;
    result.PixelPeriodsPerLine = 5000;
    result.PixelClockFreqMHZ = 480;
    result.LinAeInfo.LinAeRange.stExpTimeRange = {0.0001f, 0.03f};
    result.LinAeInfo.LinAeRange.stGainRange = {1.0f, 8.0f};
    result.LinAeInfo.LinAeRange.stIspDGainRange = {1.0f, 16.0f};
    result.LinAeInfo.LinearExp.integration_time = 0.005f;
    result.LinAeInfo.LinearExp.analog_gain = 1.5f;
    result.LinAeInfo.LinearExp.isp_dgain = 1.0f;
}
extern "C" unsigned fixture_count(int index) { return counts[index]; }
// Scalar inspection keeps vendor structs confined to this exact-header TU.
extern "C" double fixture_ae_value(int index)
{
    const auto &m = attributes.stManual.LinearAE;
    switch (index) {
    case 0:
        return attributes.AecOpType;
    case 1:
        return attributes.Enable;
    case 2:
        return m.TimeValue;
    case 3:
        return m.GainValue;
    case 4:
        return m.IspDGainValue;
    case 5:
        return m.ManualTimeEn && m.ManualGainEn && m.ManualIspDgainEn;
    case 6:
        return attributes.AecRunInterval;
    case 7:
        return attributes.stAuto.BlackDelay;
    case 8:
        return attributes.stAuto.stAntiFlicker.enable;
    case 9:
        return attributes.stAuto.stFrmRate.isFpsFix;
    case 10:
        return attributes.stAuto.stFrmRate.FpsValue;
    default:
        return -1;
    }
}
extern "C" XCamReturn rk_aiq_user_api2_ae_getExpSwAttr(const rk_aiq_sys_ctx_t *,
                                                       Uapi_ExpSwAttrV2_t *a)
{
    ++counts[8];
    if (failure == 7 || failure == 8 || (failure == 13 && counts[9]))
        return XCAM_RETURN_ERROR_FAILED;
    if (a->sync.sync_mode != RK_AIQ_UAPI_MODE_SYNC)
        return XCAM_RETURN_ERROR_PARAM;
    *a = attributes;
    a->sync.done = true;
    return XCAM_RETURN_NO_ERROR;
}
extern "C" XCamReturn rk_aiq_user_api2_ae_setExpSwAttr(const rk_aiq_sys_ctx_t *,
                                                       Uapi_ExpSwAttrV2_t a)
{
    ++counts[9];
    if (failure == 6 || failure == 9)
        return XCAM_RETURN_ERROR_FAILED;
    if (a.sync.sync_mode != RK_AIQ_UAPI_MODE_SYNC)
        return XCAM_RETURN_ERROR_PARAM;
    attributes = a;
    if (a.AecOpType == RK_AIQ_OP_MODE_MANUAL) {
        // Stand-in for native sensor quantisation: callers must read the
        // result, rather than echoing the submitted floats as measured values.
        result.LinAeInfo.LinearExp.integration_time =
            std::floor(a.stManual.LinearAE.TimeValue * 10000.0f) / 10000.0f;
        result.LinAeInfo.LinearExp.analog_gain =
            std::floor(a.stManual.LinearAE.GainValue * 8.0f) / 8.0f;
        result.LinAeInfo.LinearExp.isp_dgain = a.stManual.LinearAE.IspDGainValue;
    }
    return XCAM_RETURN_NO_ERROR;
}
extern "C" XCamReturn rk_aiq_user_api2_ae_queryExpResInfo(const rk_aiq_sys_ctx_t *,
                                                          Uapi_ExpQueryInfo_t *q)
{
    ++counts[10];
    if (failure == 10)
        return XCAM_RETURN_ERROR_FAILED;
    *q = result;
    if (failure == 11)
        q->LinAeInfo.LinAeRange.stExpTimeRange.Max = 0;
    if (failure == 12)
        q->Fps = 0;
    return XCAM_RETURN_NO_ERROR;
}
extern "C" XCamReturn rk_aiq_uapi2_sysctl_preInit(const char *, rk_aiq_working_mode_t, const char *)
{
    return XCAM_RETURN_NO_ERROR;
}
extern "C" rk_aiq_sys_ctx_t *rk_aiq_uapi2_sysctl_init(const char *, const char *, rk_aiq_error_cb,
                                                      rk_aiq_metas_cb)
{
    ++counts[0];
    return failure == 3 ? nullptr : reinterpret_cast<rk_aiq_sys_ctx_t *>(&opaque_context);
}
extern "C" XCamReturn rk_aiq_uapi2_sysctl_prepare(const rk_aiq_sys_ctx_t *, uint32_t, uint32_t,
                                                  rk_aiq_working_mode_t)
{
    ++counts[1];
    return failure == 1 ? XCAM_RETURN_ERROR_FAILED : XCAM_RETURN_NO_ERROR;
}
extern "C" XCamReturn rk_aiq_uapi2_sysctl_start(const rk_aiq_sys_ctx_t *)
{
    ++counts[2];
    return failure == 2 ? XCAM_RETURN_ERROR_FAILED : XCAM_RETURN_NO_ERROR;
}
extern "C" XCamReturn rk_aiq_uapi2_sysctl_stop(const rk_aiq_sys_ctx_t *, bool)
{
    ++counts[3];
    return XCAM_RETURN_NO_ERROR;
}
extern "C" void rk_aiq_uapi2_sysctl_deinit(rk_aiq_sys_ctx_t *) { ++counts[4]; }
extern "C" const char *rk_aiq_uapi2_sysctl_getBindedSnsEntNmByVd(const char *)
{
    return "fixture-sensor";
}
extern "C" XCamReturn rk_aiq_uapi2_getExpMode(const rk_aiq_sys_ctx_t *, opMode_t *mode)
{
    *mode = OP_AUTO;
    return failure == 7 ? XCAM_RETURN_ERROR_FAILED : XCAM_RETURN_NO_ERROR;
}
extern "C" XCamReturn rk_aiq_uapi2_getWBMode(const rk_aiq_sys_ctx_t *, opMode_t *mode)
{
    *mode = OP_AUTO;
    return XCAM_RETURN_NO_ERROR;
}
extern "C" XCamReturn rk_aiq_uapi2_setExpMode(const rk_aiq_sys_ctx_t *, opMode_t)
{
    ++counts[7];
    return failure == 6 ? XCAM_RETURN_ERROR_FAILED : XCAM_RETURN_NO_ERROR;
}
extern "C" XCamReturn rk_aiq_uapi2_setWBMode(const rk_aiq_sys_ctx_t *, opMode_t)
{
    ++counts[5];
    return failure == 5 ? XCAM_RETURN_ERROR_FAILED : XCAM_RETURN_NO_ERROR;
}
extern "C" XCamReturn rk_aiq_uapi2_getWBCT(const rk_aiq_sys_ctx_t *, unsigned int *ct)
{
    *ct = 4500;
    return XCAM_RETURN_NO_ERROR;
}
extern "C" XCamReturn rk_aiq_uapi2_setMWBCT(const rk_aiq_sys_ctx_t *, unsigned int)
{
    ++counts[6];
    return failure == 4 ? XCAM_RETURN_ERROR_FAILED : XCAM_RETURN_NO_ERROR;
}
