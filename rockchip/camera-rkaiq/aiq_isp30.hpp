#pragma once
#include "aiq_backend.hpp"
namespace camera
{
// Internal loader; only the factory supplies the production filename. Tests use
// an explicit fixture path without changing production configuration or search.
std::unique_ptr<AiqBackend> load_isp30_backend(const char *library);
} // namespace camera
