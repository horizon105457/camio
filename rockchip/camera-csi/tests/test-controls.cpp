// Typed semantic fixture. No production fallback or vendor context is created.
#include "../controls.hpp"
#include <cerrno>
#include <cstdarg>
#include <cstring>
#include <dlfcn.h>
#include <linux/videodev2.h>
#include <sys/ioctl.h>

static unsigned writes = 0;
namespace camera
{
class FixtureAiq final : public AiqBackend
{
  public:
    bool fail_mode = false, fail_auto = true, manual_available = true;
    AiqMode exposure_mode = AiqMode::Automatic;
    void discover(const Config &, std::vector<CaptureCandidate> &) override {}
    void start(Config &) override {}
    void stop() noexcept override {}
    AiqMode mode(bool wb) const override
    {
        if (fail_mode)
            throw ControlError("BackendFailure", "fixture mode failure");
        return wb ? AiqMode::Automatic : exposure_mode;
    }
    bool temperature(unsigned &kelvin) const override
    {
        kelvin = 4500;
        return true;
    }
    WhiteBalanceRange white_balance_range() const override { return {3000, 7000, 100}; }
    ExposureLimits exposure_limits() const override
    {
        return manual_available ? ExposureLimits{100, 30000, 1, 8} : ExposureLimits{};
    }
    Exposure exposure() const override
    {
        return manual_available ? Exposure{1000, 2.125} : Exposure{};
    }
    void manual_exposure(double, double) override
    {
        ++writes;
        exposure_mode = AiqMode::Manual;
    }
    void automatic(bool) override
    {
        ++writes;
        if (fail_auto)
            throw ControlError("BackendFailure", "fixture write failure");
        exposure_mode = AiqMode::Automatic;
    }
    void manual_white_balance(unsigned) override
    {
        ++writes;
        throw ControlError("PartialApply", "fixture temperature failure", true);
    }
};
class ControlsFixture
{
  public:
    static void csi_manual_exposure_capability()
    {
        Config c;
        c.source = "csi";
        Controls controls(c);
        controls.aiq = std::make_unique<FixtureAiq>();
        GVariant *caps = g_variant_ref_sink(controls.capabilities());
        GVariant *exposure = g_variant_lookup_value(caps, "exposure", G_VARIANT_TYPE_VARDICT);
        GVariant *modes = g_variant_lookup_value(exposure, "modes", G_VARIANT_TYPE_STRING_ARRAY);
        gsize count = 0;
        const char **names = g_variant_get_strv(modes, &count);
        g_assert_cmpuint(count, ==, 2);
        g_assert_cmpstr(names[1], ==, "manual");
        GVariant *gain = g_variant_lookup_value(exposure, "gain", G_VARIANT_TYPE_VARDICT);
        const char *unit = nullptr;
        g_assert_true(g_variant_lookup(gain, "unit", "&s", &unit));
        g_assert_cmpstr(unit, ==, "linear");
        g_assert_null(g_variant_lookup_value(gain, "step", nullptr)); // No guessed sensor step.
        g_variant_unref(gain);
        g_free(names);
        g_variant_unref(modes);
        g_variant_unref(exposure);
        g_variant_unref(caps);
    }
    static void manual_result_and_auto_roundtrip()
    {
        writes = 0;
        Config c;
        c.source = "csi";
        c.fps_n = 30;
        c.fps_d = 1;
        Controls controls(c);
        auto backend = std::make_unique<FixtureAiq>();
        backend->fail_auto = false;
        controls.aiq = std::move(backend);
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&b, "{sv}", "mode", g_variant_new_string("manual"));
        g_variant_builder_add(&b, "{sv}", "time_us", g_variant_new_double(1024));
        g_variant_builder_add(&b, "{sv}", "gain", g_variant_new_double(2.2));
        GVariant *request = g_variant_ref_sink(g_variant_builder_end(&b));
        controls.set(request, false);
        GVariant *state = g_variant_ref_sink(controls.state(false));
        double time = 0, gain = 0;
        const char *mode = nullptr;
        g_assert_true(g_variant_lookup(state, "time_us", "d", &time));
        g_assert_cmpfloat(time, ==, 1000);
        g_assert_true(g_variant_lookup(state, "gain", "d", &gain));
        g_assert_cmpfloat(gain, ==, 2.125);
        g_assert_true(g_variant_lookup(state, "mode", "&s", &mode));
        g_assert_cmpstr(mode, ==, "manual");
        g_variant_unref(state);
        g_variant_unref(request);
        g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&b, "{sv}", "mode", g_variant_new_string("auto"));
        request = g_variant_ref_sink(g_variant_builder_end(&b));
        controls.set(request, false);
        g_assert_true(controls.aiq->mode(false) == AiqMode::Automatic);
        g_assert_cmpuint(writes, ==, 2);
        g_assert_cmpuint(c.fps_n, ==, 30);
        g_assert_cmpuint(c.fps_d, ==, 1);
        g_variant_unref(request);
    }
    static void missing_manual_is_not_advertised()
    {
        writes = 0;
        Config c;
        c.source = "csi";
        Controls controls(c);
        auto backend = std::make_unique<FixtureAiq>();
        backend->manual_available = false;
        controls.aiq = std::move(backend);
        GVariant *caps = g_variant_ref_sink(controls.capabilities());
        GVariant *exposure = g_variant_lookup_value(caps, "exposure", G_VARIANT_TYPE_VARDICT);
        GVariant *modes = g_variant_lookup_value(exposure, "modes", G_VARIANT_TYPE_STRING_ARRAY);
        gsize count = 0;
        const char **names = g_variant_get_strv(modes, &count);
        g_assert_cmpuint(count, ==, 1);
        g_assert_cmpstr(names[0], ==, "auto");
        g_free(names);
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&b, "{sv}", "mode", g_variant_new_string("manual"));
        g_variant_builder_add(&b, "{sv}", "time_us", g_variant_new_double(1000));
        g_variant_builder_add(&b, "{sv}", "gain", g_variant_new_double(2));
        GVariant *request = g_variant_ref_sink(g_variant_builder_end(&b));
        bool rejected = false;
        try {
            controls.set(request, false);
        } catch (const ControlError &error) {
            rejected = error.name == "NotSupported";
        }
        g_assert_true(rejected);
        g_assert_cmpuint(writes, ==, 0);

        g_variant_unref(request);
        g_variant_unref(modes);
        g_variant_unref(exposure);
        g_variant_unref(caps);
    }
    static void backend_failure_is_not_success()
    {
        writes = 0;
        Config c;
        c.source = "csi";
        Controls controls(c);
        controls.aiq = std::make_unique<FixtureAiq>();
        GVariantBuilder b;
        g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
        g_variant_builder_add(&b, "{sv}", "mode", g_variant_new_string("auto"));
        GVariant *request = g_variant_ref_sink(g_variant_builder_end(&b));
        bool failed = false;
        try {
            controls.set(request, false);
        } catch (const ControlError &error) {
            failed = error.name == "BackendFailure";
        }
        g_assert_true(failed);
        g_assert_cmpuint(writes, ==, 1);
        g_variant_unref(request);
    }
    static void white_balance_partial_and_range()
    {
        writes = 0;
        Config c;
        c.source = "csi";
        Controls controls(c);
        controls.aiq = std::make_unique<FixtureAiq>();
        for (guint temperature : {2800, 4501, 4500}) {
            GVariantBuilder b;
            g_variant_builder_init(&b, G_VARIANT_TYPE_VARDICT);
            g_variant_builder_add(&b, "{sv}", "mode", g_variant_new_string("manual"));
            g_variant_builder_add(&b, "{sv}", "temperature_kelvin",
                                  g_variant_new_uint32(temperature));
            GVariant *request = g_variant_ref_sink(g_variant_builder_end(&b));
            bool failed = false;
            try {
                controls.set(request, true);
            } catch (const ControlError &error) {
                failed = temperature != 4500 ? error.name == "OutOfRange" && !error.partial
                                             : error.name == "PartialApply" && error.partial;
            }
            g_assert_true(failed);
            g_variant_unref(request);
        }
        g_assert_cmpuint(writes, ==, 1);
    }
    static void failed_read_does_not_advertise_control()
    {
        Config c;
        c.source = "csi";
        Controls controls(c);
        auto backend = std::make_unique<FixtureAiq>();
        backend->fail_mode = true;
        controls.aiq = std::move(backend);
        GVariant *caps = g_variant_ref_sink(controls.capabilities());
        GVariant *group = g_variant_lookup_value(caps, "exposure", G_VARIANT_TYPE_VARDICT);
        gboolean supported = true;
        g_assert_true(g_variant_lookup(group, "supported", "b", &supported));
        g_assert_false(supported);
        g_variant_unref(group);
        g_variant_unref(caps);
        bool failed = false;
        try {
            GVariant *state = g_variant_ref_sink(controls.state(false));
            g_variant_unref(state);
        } catch (const ControlError &error) {
            failed = error.name == "BackendFailure";
        }
        g_assert_true(failed);
    }
};
} // namespace camera
int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, nullptr);
    g_test_add_func("/camera-csi/controls/csi-native-manual-capability",
                    camera::ControlsFixture::csi_manual_exposure_capability);
    g_test_add_func("/camera-csi/controls/csi-reported-result-and-auto",
                    camera::ControlsFixture::manual_result_and_auto_roundtrip);
    g_test_add_func("/camera-csi/controls/no-missing-manual-symbols",
                    camera::ControlsFixture::missing_manual_is_not_advertised);
    g_test_add_func("/camera-csi/controls/backend-failure",
                    camera::ControlsFixture::backend_failure_is_not_success);
    g_test_add_func("/camera-csi/controls/wb-partial-and-range",
                    camera::ControlsFixture::white_balance_partial_and_range);
    g_test_add_func("/camera-csi/controls/read-failure",
                    camera::ControlsFixture::failed_read_does_not_advertise_control);
    return g_test_run();
}
