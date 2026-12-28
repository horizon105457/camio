// Native loader/lifecycle fixture; the fake SDK is never part of production.
#include "../aiq_backend.hpp"
#include "../aiq_isp30.hpp"
#include "../aiq_isp39.hpp"
#include <dlfcn.h>
#include <glib.h>
#include <memory>
#include <stdexcept>
#include <cmath>
#include <limits>

static std::string fixture_isp30, fixture_isp39;

static void packaged_isp()
{
#if RKROBOT_CAMERA_ISP_ABI == 30 || RKROBOT_CAMERA_ISP_ABI == 39
    const char *other = RKROBOT_CAMERA_ISP_ABI == 30 ? "rockchip,rk3576" : "rockchip,rk3588";
    bool rejected = false;
    try {
        camera::make_aiq_backend("auto", other);
    } catch (const std::runtime_error &error) {
        rejected =
            std::string(error.what()).find("adapter does not match this SoC") != std::string::npos;
    }
    g_assert_true(rejected); // Reject the package/SoC mismatch before dlopen.
#endif
}

static void selection()
{
    constexpr char dt[] = "vendor,board\0rockchip,rk3588s\0";
    auto selected = camera::select_aiq_backend("auto", std::string(dt, sizeof(dt) - 1));
    g_assert_cmpstr(selected.c_str(), ==, "rkaiq-isp30");
    selected = camera::select_aiq_backend("rkaiq-isp30", "rockchip,rk3588");
    g_assert_cmpstr(selected.c_str(), ==, "rkaiq-isp30");
    for (const auto &request : {"auto", "rkaiq-isp39"}) {
        selected = camera::select_aiq_backend(request, "rockchip,rk3576");
        g_assert_cmpstr(selected.c_str(), ==, "rkaiq-isp39");
    }
    for (const auto &dt_value :
         {"", "rockchip,rk3568", "rockchip,rk3588s-extra", "vendor,unknown"}) {
        for (const auto &request : {"auto", "rkaiq-isp30", "rkaiq-isp39"}) {
            bool rejected = false;
            try {
                camera::select_aiq_backend(request, dt_value);
            } catch (const std::runtime_error &) {
                rejected = true;
            }
            g_assert_true(rejected);
        }
    }
    for (const auto &request : {"rkaiq-isp39", "unknown", ""}) {
        bool rejected = false;
        try {
            camera::select_aiq_backend(request, "rockchip,rk3588");
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        g_assert_true(rejected);
    }
    constexpr char ambiguous[] = "rockchip,rk3588\0rockchip,rk3576\0";
    bool rejected = false;
    try {
        camera::select_aiq_backend("auto", std::string(ambiguous, sizeof(ambiguous) - 1));
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    g_assert_true(rejected);
    rejected = false;
    try {
        camera::select_aiq_backend("rkaiq-isp30", "rockchip,rk3576");
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    g_assert_true(rejected);
    rejected = false;
    try {
        camera::make_aiq_backend("auto", "rockchip,rk3568");
    } catch (const std::runtime_error &error) {
        rejected = std::string(error.what()).find("CSI SoC") != std::string::npos;
    }
    g_assert_true(rejected); // Rejected by selection before any vendor loader call.
}
static void missing_library()
{
    const gint64 before = g_get_monotonic_time();
    for (auto loader : {camera::load_isp30_backend, camera::load_isp39_backend})
        for (const char *path : {"/nonexistent/rkrobot-test-librkaiq.so", "libc.so.6"}) {
            bool rejected = false;
            try {
                loader(path);
            } catch (const std::runtime_error &) {
                rejected = true;
            }
            g_assert_true(rejected);
        }
    g_assert_cmpint(g_get_monotonic_time() - before, <, 1000000);
}
struct BackendFixture {
    const char *path;
    std::unique_ptr<camera::AiqBackend> (*load)(const char *);
};
static void lifecycle(gconstpointer data)
{
    const auto &fixture = *static_cast<const BackendFixture *>(data);
    const char *fixture_path = fixture.path;
    void *library = dlopen(fixture_path, RTLD_NOW | RTLD_LOCAL);
    g_assert_nonnull(library);
    auto reset = reinterpret_cast<void (*)(int)>(dlsym(library, "fixture_reset"));
    auto count = reinterpret_cast<unsigned (*)(int)>(dlsym(library, "fixture_count"));
    g_assert_nonnull(reset);
    g_assert_nonnull(count);
    camera::Config c;
    c.sensor_entity = "fixture-sensor";
    c.iq_directory = "/fixture";
    c.sensor_width = 1920;
    c.sensor_height = 1080;
    c.fps_n = 30;
    c.fps_d = 1;
    // 1=prepare fails, 2=start fails, 3=init fails; no started-context stop.
    for (int failure : {1, 2, 3}) {
        reset(failure);
        auto backend = fixture.load(fixture_path);
        auto layout = backend->metadata_layout();
        if (fixture.load == camera::load_isp39_backend) {
            g_assert_cmpuint(layout.params_bytes, >, 0);
            g_assert_cmpuint(layout.statistics_bytes, >, 0);
            g_assert_cmpuint(layout.statistics_bytes % 16, ==, 0);
        } else {
            g_assert_cmpuint(layout.params_bytes, ==, 0);
            g_assert_cmpuint(layout.statistics_bytes, ==, 0);
        }
        bool rejected = false;
        try {
            backend->start(c);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        g_assert_true(rejected);
        g_assert_false(backend->active());
        backend->stop();
        backend.reset();
        g_assert_cmpuint(count(0), ==, 1);
        g_assert_cmpuint(count(3), ==, 0);
        g_assert_cmpuint(count(4), ==, failure == 3 ? 0 : 1);
    }
    reset(0);
    {
        auto backend = fixture.load(fixture_path);
        auto sensor = backend->bound_sensor("/dev/fixture");
        g_assert_cmpstr(sensor.c_str(), ==, "fixture-sensor");
        backend->start(c);
        g_assert_true(backend->active());
        g_assert_true(backend->mode(false) == camera::AiqMode::Automatic);
        backend->stop();
        backend->stop();
        g_assert_false(backend->active());
    }
    for (int index : {0, 1, 2, 3, 4})
        g_assert_cmpuint(count(index), ==, 1);
    for (int failure : {4, 5, 6, 7}) {
        reset(failure);
        auto backend = fixture.load(fixture_path);
        backend->start(c);
        bool rejected = false;
        try {
            if (failure == 7)
                backend->mode(false);
            else if (failure == 6)
                backend->automatic(false);
            else
                backend->manual_white_balance(4500);
        } catch (const camera::ControlError &error) {
            const bool partial =
                failure == 4 || (failure == 6 && fixture.load == camera::load_isp30_backend);
            rejected = error.name == (partial ? "PartialApply" : "BackendFailure") &&
                       error.partial == partial;
        }
        g_assert_true(rejected);
        if (failure == 4 || failure == 5) {
            g_assert_cmpuint(count(5), ==, 1);
            g_assert_cmpuint(count(6), ==, failure == 4 ? 1 : 0);
        }
        backend.reset();
        g_assert_cmpuint(count(3), ==, 1);
        g_assert_cmpuint(count(4), ==, 1);
    }
    dlclose(library);
}
static void native_exposure()
{
    const char *path = fixture_isp30.c_str();
    void *library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    g_assert_nonnull(library);
    auto reset = reinterpret_cast<void (*)(int)>(dlsym(library, "fixture_reset"));
    auto count = reinterpret_cast<unsigned (*)(int)>(dlsym(library, "fixture_count"));
    auto value = reinterpret_cast<double (*)(int)>(dlsym(library, "fixture_ae_value"));
    g_assert_nonnull(reset);
    g_assert_nonnull(count);
    g_assert_nonnull(value);
    camera::Config c;
    c.sensor_entity = "fixture-sensor";
    c.sensor_width = 1920;
    c.sensor_height = 1080;
    c.fps_n = 30;
    c.fps_d = 1;
    reset(0);
    {
        auto backend = camera::load_isp30_backend(path);
        backend->start(c);
        const auto bounds = backend->exposure_limits();
        g_assert_cmpfloat_with_epsilon(bounds.minimum_time_us, 100, 0.01);
        g_assert_cmpfloat_with_epsilon(bounds.maximum_time_us, 30000, 0.01);
        g_assert_cmpfloat(bounds.minimum_gain, ==, 1);
        g_assert_cmpfloat(bounds.maximum_gain, ==, 8);
        backend->manual_exposure(1024, 2.2);
        g_assert_cmpuint(count(9), ==, 1);
        g_assert_cmpuint(count(7), ==, 0);
        g_assert_true(backend->mode(false) == camera::AiqMode::Manual);
        g_assert_cmpfloat_with_epsilon(value(2), 0.001024, 0.00000001);
        g_assert_cmpfloat_with_epsilon(value(3), 2.2, 0.000001);
        for (int i : {1, 4, 5, 8, 9})
            g_assert_cmpfloat(value(i), ==, 1);
        g_assert_cmpfloat(value(6), ==, 3);
        g_assert_cmpfloat(value(7), ==, 7);
        g_assert_cmpfloat(value(10), ==, 30);
        const auto actual = backend->exposure();
        g_assert_cmpfloat_with_epsilon(actual.time_us, 1000, 0.01);
        g_assert_cmpfloat(actual.gain, ==, 2.125);
        for (const auto &invalid : {std::pair<double, double>{99, 2},
                                    {31000, 2},
                                    {1000, 0.9},
                                    {1000, 9},
                                    {std::numeric_limits<double>::infinity(), 2},
                                    {1000, NAN}}) {
            bool rejected = false;
            try {
                backend->manual_exposure(invalid.first, invalid.second);
            } catch (const camera::ControlError &e) {
                rejected = e.name == "OutOfRange" && !e.partial;
            }
            g_assert_true(rejected);
        }
        g_assert_cmpuint(count(9), ==, 1); // Invalid requests never reach the native mutator.
        backend->automatic(false);
        g_assert_true(backend->mode(false) == camera::AiqMode::Automatic);
        g_assert_cmpuint(count(9), ==, 2);
        g_assert_cmpfloat(value(6), ==, 3);
        g_assert_cmpfloat(value(7), ==, 7);
        g_assert_cmpfloat(value(8), ==, 1);
        g_assert_cmpfloat(value(9), ==, 1);
    }
    for (int failure : {8, 9, 10, 11, 12, 13}) {
        reset(failure);
        auto backend = camera::load_isp30_backend(path);
        backend->start(c);
        bool rejected = false;
        try {
            backend->manual_exposure(1000, 2);
        } catch (const camera::ControlError &e) {
            rejected = e.name == ((failure == 9 || failure == 13)    ? "PartialApply"
                                  : (failure == 11 || failure == 12) ? "NotSupported"
                                                                     : "BackendFailure");
        }
        g_assert_true(rejected);
        g_assert_cmpuint(count(9), ==, (failure == 9 || failure == 13) ? 1 : 0);
    }
    reset(0);
    c.fps_n = 60;
    {
        auto backend = camera::load_isp30_backend(path);
        backend->start(c);
        bool rejected = false;
        try {
            backend->manual_exposure(17000, 2);
        } catch (const camera::ControlError &e) {
            rejected = e.name == "OutOfRange";
        }
        g_assert_true(rejected);
        g_assert_cmpuint(count(9), ==, 0);
    }
    {
        const char *isp39 = fixture_isp39.c_str();
        auto backend = camera::load_isp39_backend(isp39);
        backend->start(c);
        g_assert_cmpfloat(backend->exposure_limits().maximum_time_us, ==, 0);
        bool rejected = false;
        try {
            backend->manual_exposure(1000, 2);
        } catch (const camera::ControlError &e) {
            rejected = e.name == "NotSupported";
        }
        g_assert_true(rejected); // This feature does not admit the ISP39 BSP pairing.
    }
    dlclose(library);
}
int main(int argc, char **argv)
{
    // Same adjacent fixtures in build tree and explicit test package.
    gchar *executable = g_canonicalize_filename(argv[0], nullptr);
    gchar *directory = g_path_get_dirname(executable);
    fixture_isp30 = std::string(directory) + "/libfixture-rkaiq-isp30.so";
    fixture_isp39 = std::string(directory) + "/libfixture-rkaiq-isp39.so";
    g_free(directory);
    g_free(executable);
    if (argc == 2 && std::string(argv[1]) == "--libraries-only") {
#if RKROBOT_CAMERA_ISP_ABI != 39
        auto isp30 = camera::load_isp30_backend("librkaiq.so");
#endif
#if RKROBOT_CAMERA_ISP_ABI != 30
        auto isp39 = camera::load_isp39_backend("/usr/lib/rkrobot/aiq/isp39/librkaiq.so");
#endif
        g_print("PASS exact production SDK constructors/loaders only; no context or devices\n");
        return 0;
    }
    const BackendFixture isp30{fixture_isp30.c_str(), camera::load_isp30_backend};
    const BackendFixture isp39{fixture_isp39.c_str(), camera::load_isp39_backend};
    g_test_init(&argc, &argv, nullptr);
    g_test_add_func("/camera-service/aiq/selection", selection);
    g_test_add_func("/camera-service/aiq/packaged-isp", packaged_isp);
    g_test_add_func("/camera-service/aiq/missing-library-or-symbol", missing_library);
    g_test_add_data_func("/camera-service/aiq/lifecycle-isp30", &isp30, lifecycle);
    g_test_add_data_func("/camera-service/aiq/lifecycle-isp39", &isp39, lifecycle);
    g_test_add_func("/camera-service/aiq/native-manual-exposure", native_exposure);
    return g_test_run();
}
