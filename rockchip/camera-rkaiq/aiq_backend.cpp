#include "aiq_backend.hpp"
#include "aiq_isp30.hpp"
#include "aiq_isp39.hpp"
#include <algorithm>
#include <fstream>
#include <iterator>
#include <sstream>

#ifndef RKROBOT_CAMERA_ISP_ABI
#define RKROBOT_CAMERA_ISP_ABI 0
#endif

namespace camera
{
std::string system_aiq_compatible()
{
    std::ifstream file("/sys/firmware/devicetree/base/compatible", std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), {});
}
std::string select_aiq_backend(const std::string &request, const std::string &compatible)
{
    if (request != "auto" && request != "rkaiq-isp30" && request != "rkaiq-isp39")
        throw std::runtime_error("aiq.backend must be auto, rkaiq-isp30 or rkaiq-isp39");
    std::string selected;
    bool other_soc = false;
    std::istringstream tokens(compatible);
    std::string token;
    while (std::getline(tokens, token, '\0')) {
        std::string candidate;
        if (token == "rockchip,rk3588" || token == "rockchip,rk3588s")
            candidate = "rkaiq-isp30";
        else if (token == "rockchip,rk3576")
            candidate = "rkaiq-isp39";
        else if (token.rfind("rockchip,rk", 0) == 0) {
            std::string digits = token.substr(11);
            if (!digits.empty() && digits.back() == 's')
                digits.pop_back();
            if (!digits.empty() && std::all_of(digits.begin(), digits.end(),
                                               [](char c) { return c >= '0' && c <= '9'; }))
                other_soc = true;
        }
        if (!candidate.empty()) {
            if (!selected.empty() && selected != candidate)
                other_soc = true;
            selected = candidate;
        }
    }
    if (selected.empty() || other_soc || (request != "auto" && request != selected))
        throw std::runtime_error(
            "CSI SoC is unknown, ambiguous or mismatches selected RKAIQ backend");
    return selected;
}
std::unique_ptr<AiqBackend> make_aiq_backend(const std::string &request,
                                             const std::string &compatible)
{
    auto selected =
        select_aiq_backend(request, compatible); // Reject before any SDK library load or call.
#if RKROBOT_CAMERA_ISP_ABI == 30
    if (selected != "rkaiq-isp30")
        throw std::runtime_error("Installed CSI ISP30 adapter does not match this SoC");
    return load_isp30_backend("librkaiq.so");
#elif RKROBOT_CAMERA_ISP_ABI == 39
    if (selected != "rkaiq-isp39")
        throw std::runtime_error("Installed CSI ISP39 adapter does not match this SoC");
    return load_isp39_backend("/usr/lib/rkrobot/aiq/isp39/librkaiq.so");
#elif RKROBOT_CAMERA_ISP_ABI == 0
    if (selected == "rkaiq-isp30")
        return load_isp30_backend("librkaiq.so");
    return load_isp39_backend("/usr/lib/rkrobot/aiq/isp39/librkaiq.so");
#else
#error Unsupported RKROBOT_CAMERA_ISP_ABI
#endif
}
} // namespace camera
