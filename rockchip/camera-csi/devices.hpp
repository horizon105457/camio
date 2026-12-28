#pragma once
#include "platform.hpp"
namespace camera
{
CaptureCandidate choose_capture(const Config &, const std::vector<CaptureCandidate> &);
std::string select_capture_device(Config &, std::unique_ptr<AiqBackend> &);
} // namespace camera
