#include "controls.hpp"
#include <cmath>
namespace camera
{
namespace
{
void add(GVariantBuilder &b, const char *key, GVariant *v)
{
    g_variant_builder_add(&b, "{sv}", key, v);
}
GVariant *field(const char *type, const char *unit, double minimum, double maximum, double step)
{
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    add(b, "type", g_variant_new_string(type));
    add(b, "unit", g_variant_new_string(unit));
    add(b, "writable", g_variant_new_boolean(TRUE));
    add(b, "bounds_known", g_variant_new_boolean(TRUE));
    if (g_str_equal(type, "u")) {
        add(b, "min", g_variant_new_uint32(minimum));
        add(b, "max", g_variant_new_uint32(maximum));
        add(b, "step", g_variant_new_uint32(step));
    } else {
        add(b, "min", g_variant_new_double(minimum));
        add(b, "max", g_variant_new_double(maximum));
        if (step > 0)
            add(b, "step", g_variant_new_double(step));
    }
    return g_variant_builder_end(&b);
}
const char *mode(GVariant *request, bool wb)
{
    if (!request || !g_variant_is_of_type(request, G_VARIANT_TYPE_VARDICT))
        throw ControlError("InvalidArgument", "control request must be a dictionary");
    GVariantIter iter;
    const gchar *key;
    GVariant *value;
    g_variant_iter_init(&iter, request);
    while (g_variant_iter_next(&iter, "{&sv}", &key, &value)) {
        bool ok = g_str_equal(key, "mode") ||
                  (wb ? g_str_equal(key, "temperature_kelvin")
                      : g_str_equal(key, "time_us") || g_str_equal(key, "gain"));
        g_variant_unref(value);
        if (!ok)
            throw ControlError("InvalidArgument", "unknown control key");
    }
    const char *value_mode = nullptr;
    if (!g_variant_lookup(request, "mode", "&s", &value_mode) ||
        (!g_str_equal(value_mode, "auto") && !g_str_equal(value_mode, "manual")))
        throw ControlError("InvalidArgument", "control mode must be auto or manual");
    if (g_str_equal(value_mode, "auto") && g_variant_n_children(request) != 1)
        throw ControlError("InvalidArgument", "auto mode accepts only mode");
    return value_mode;
}
} // namespace
Controls::~Controls() { stop(); }
void Controls::start(std::unique_ptr<AiqBackend> backend)
{
    if (!backend)
        throw ControlError("BackendFailure", "CSI platform not resolved");
    aiq = std::move(backend);
    try {
        aiq->start(config);
    } catch (...) {
        stop();
        throw;
    }
}
void Controls::stop()
{
    if (aiq) {
        aiq->stop();
        aiq.reset();
    }
}
GVariant *Controls::capabilities() const
{
    GVariantBuilder b;
    g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
    for (bool wb : {false, true}) {
        GVariantBuilder group;
        g_variant_builder_init(&group, G_VARIANT_TYPE_VARDICT);
        WhiteBalanceRange range = aiq ? aiq->white_balance_range() : WhiteBalanceRange{};
        ExposureLimits limits{};
        bool supported = false, manual = false;
        if (aiq) {
            try {
                supported = aiq->mode(wb) != AiqMode::Unknown;
            } catch (const ControlError &) {
            }
            if (supported && !wb) {
                try {
                    limits = aiq->exposure_limits();
                } catch (const ControlError &) {
                }
            }
            manual = supported && (wb ? range.step > 0 : limits.maximum_time_us > 0);
        }
        add(group, "supported", g_variant_new_boolean(supported));
        add(group, "mutable_while_streaming", g_variant_new_boolean(supported));
        const char *modes[] = {supported ? "auto" : nullptr, manual ? "manual" : nullptr, nullptr};
        add(group, "modes", g_variant_new_strv(modes, -1));
        if (!supported)
            add(group, "reason", g_variant_new_string("CSI platform control is not available"));
        else if (!manual)
            add(group, "reason",
                g_variant_new_string("CSI platform does not expose verified manual control"));
        if (manual) {
            const char *exposure_fields[] = {"time_us", "gain", nullptr};
            const char *wb_fields[] = {"temperature_kelvin", nullptr};
            add(group, "manual_required_fields",
                g_variant_new_strv(wb ? wb_fields : exposure_fields, -1));
            if (wb)
                add(group, "temperature_kelvin",
                    field("u", "kelvin", range.minimum, range.maximum, range.step));
            else {
                add(group, "time_us",
                    field("d", "microseconds", limits.minimum_time_us, limits.maximum_time_us, 0));
                add(group, "gain",
                    field("d", "linear", limits.minimum_gain, limits.maximum_gain, 0));
            }
        }
        add(b, wb ? "white_balance" : "exposure", g_variant_builder_end(&group));
    }
    return g_variant_builder_end(&b);
}
GVariant *Controls::state(bool wb) const
{
    if (!aiq)
        throw ControlError("BackendFailure", "CSI controls are not active");
    GVariantBuilder reported;
    g_variant_builder_init(&reported, G_VARIANT_TYPE_VARDICT);
    const auto actual = aiq->mode(wb);
    if (actual != AiqMode::Unknown)
        add(reported, "mode",
            g_variant_new_string(actual == AiqMode::Automatic ? "auto" : "manual"));
    if (wb) {
        guint temperature = 0;
        if (aiq->temperature(temperature))
            add(reported, "temperature_kelvin", g_variant_new_uint32(temperature));
    } else {
        const auto exposure = aiq->exposure();
        if (exposure.time_us > 0 && exposure.gain > 0) {
            add(reported, "time_us", g_variant_new_double(exposure.time_us));
            add(reported, "gain", g_variant_new_double(exposure.gain));
        }
    }
    return g_variant_builder_end(&reported);
}
void Controls::set(GVariant *request, bool wb)
{
    const char *value_mode = mode(request, wb);
    if (!aiq)
        throw ControlError("BackendFailure", "CSI controls are not active");
    GVariant *caps = g_variant_ref_sink(capabilities());
    GVariant *group =
        g_variant_lookup_value(caps, wb ? "white_balance" : "exposure", G_VARIANT_TYPE_VARDICT);
    GVariant *modes = g_variant_lookup_value(group, "modes", G_VARIANT_TYPE_STRING_ARRAY);
    bool allowed = false;
    GVariantIter iter;
    const char *entry;
    g_variant_iter_init(&iter, modes);
    while (g_variant_iter_next(&iter, "&s", &entry))
        if (g_str_equal(entry, value_mode))
            allowed = true;
    g_variant_unref(modes);
    g_variant_unref(group);
    g_variant_unref(caps);
    if (!allowed)
        throw ControlError("NotSupported", "requested control mode is unavailable");
    if (g_str_equal(value_mode, "auto"))
        aiq->automatic(wb);
    else if (wb) {
        guint temperature = 0;
        if (g_variant_n_children(request) != 2 ||
            !g_variant_lookup(request, "temperature_kelvin", "u", &temperature))
            throw ControlError("InvalidArgument",
                               "manual white balance requires temperature_kelvin:u");
        auto range = aiq->white_balance_range();
        if (!range.step || temperature < range.minimum || temperature > range.maximum ||
            (temperature - range.minimum) % range.step)
            throw ControlError("OutOfRange", "colour temperature outside platform range/step");
        aiq->manual_white_balance(temperature);
    } else {
        double time_us = 0, gain = 0;
        if (g_variant_n_children(request) != 3 ||
            !g_variant_lookup(request, "time_us", "d", &time_us) ||
            !g_variant_lookup(request, "gain", "d", &gain) || !std::isfinite(time_us) ||
            !std::isfinite(gain))
            throw ControlError("InvalidArgument",
                               "manual exposure requires finite time_us:d and gain:d");
        auto limits = aiq->exposure_limits();
        if (time_us < limits.minimum_time_us || time_us > limits.maximum_time_us ||
            gain < limits.minimum_gain || gain > limits.maximum_gain)
            throw ControlError("OutOfRange", "exposure outside platform range");
        aiq->manual_exposure(time_us, gain);
    }
}
} // namespace camera
