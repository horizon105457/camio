#include "aiq_isp30.hpp"
#include "aiq_rkaiq_impl.hpp"
namespace camera
{
std::unique_ptr<AiqBackend> load_isp30_backend(const char *library)
{
    return std::make_unique<NativeAiq>(library);
}
} // namespace camera
