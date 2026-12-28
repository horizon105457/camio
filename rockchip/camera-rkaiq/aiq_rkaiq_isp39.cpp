#include "aiq_isp39.hpp"
#include "aiq_rkaiq_impl.hpp"
#include <common/rk-isp39-config.h>
namespace camera
{
std::unique_ptr<AiqBackend> load_isp39_backend(const char *library)
{
    // Sizes come from this exact library's own headers, never a guessed struct.
    const AiqMetadataLayout layout{sizeof(isp39_isp_params_cfg),
                                   ((sizeof(rkisp39_stat_buffer) + 15) / 16) * 16};
    return std::make_unique<NativeAiq>(
        library, layout, false); // Manual AE remains ISP30-only pending BSP qualification.
}
} // namespace camera
