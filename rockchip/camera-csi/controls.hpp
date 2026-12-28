#pragma once
#include "config.hpp"
#include "platform.hpp"
#include <gio/gio.h>
namespace camera
{
class Controls
{
    friend class ControlsFixture;
    Config &config;
    std::unique_ptr<AiqBackend> aiq;

  public:
    explicit Controls(Config &c) : config(c) {}
    ~Controls();
    Controls(const Controls &) = delete;
    Controls &operator=(const Controls &) = delete;
    void start(std::unique_ptr<AiqBackend> backend);
    void stop();
    GVariant *capabilities() const;
    GVariant *state(bool wb) const;
    void set(GVariant *request, bool wb);
};
} // namespace camera
