#pragma once
#include "aiq_backend.hpp"
namespace camera
{
std::unique_ptr<AiqBackend> load_isp39_backend(const char *library);
}
