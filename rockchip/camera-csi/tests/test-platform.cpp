#include "../platform.hpp"
#include <dlfcn.h>
#include <glib.h>
#include <unistd.h>
namespace
{
std::string fixture_path, bad_fixture_path;
const char *fixture = nullptr;
void loader()
{
    g_assert_null(camera::make_camera_platform(true, "/not-installed/camera-platform.so").get());
    for (const char *path : {"/not-installed/camera-platform.so",
                             "/lib/aarch64-linux-gnu/libc.so.6", bad_fixture_path.c_str()}) {
        bool rejected = false;
        try {
            camera::make_camera_platform(false, path);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        g_assert_true(rejected);
    }
    char folder[] = "/tmp/rkrobot-platform-XXXXXX";
    g_assert_nonnull(g_mkdtemp(folder));
    std::string broken = std::string(folder) + "/platform.so";
    g_assert_cmpint(symlink("missing.so", broken.c_str()), ==, 0);
    bool rejected = false;
    try {
        camera::make_camera_platform(true, broken.c_str());
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    unlink(broken.c_str());
    rmdir(folder);
    g_assert_true(rejected); // Installed-but-broken is not an absent prerequisite.
}
void lifecycle()
{
    void *library = dlopen(fixture, RTLD_NOW | RTLD_LOCAL);
    g_assert_nonnull(library);
    auto reset = reinterpret_cast<void (*)(int)>(dlsym(library, "fixture_reset"));
    auto count = reinterpret_cast<unsigned (*)(int)>(dlsym(library, "fixture_count"));
    g_assert_nonnull(reset);
    g_assert_nonnull(count);
    reset(0);
    {
        auto platform = camera::make_camera_platform(false, fixture);
        const auto range = platform->white_balance_range();
        g_assert_cmpuint(range.minimum, ==, 3000);
        g_assert_cmpuint(range.maximum, ==, 7000);
        g_assert_cmpuint(range.step, ==, 100);
        camera::Config c;
        c.aiq_backend = "opaque-provider";
        c.sensor_entity = "fixture-sensor";
        std::vector<camera::CaptureCandidate> candidates;
        platform->discover(c, candidates);
        g_assert_cmpuint(candidates.size(), ==, 1);
        g_assert_cmpstr(candidates[0].device.c_str(), ==, "/dev/video41");
        platform->start(c);
        g_assert_cmpuint(c.sensor_width, ==, 4224);
        g_assert_cmpuint(c.sensor_height, ==, 3136);
        g_assert_true(platform->mode(false) == camera::AiqMode::Automatic);
        unsigned kelvin = 0;
        g_assert_true(platform->temperature(kelvin));
        g_assert_cmpuint(kelvin, ==, 4500);
        bool partial = false;
        try {
            platform->manual_white_balance(4500);
        } catch (const camera::ControlError &e) {
            partial = e.partial && e.name == "PartialApply";
        }
        g_assert_true(partial);
        platform->stop();
        platform->stop();
    }
    for (int n = 0; n < 4; ++n)
        g_assert_cmpuint(count(n), ==, 1);
    reset(2);
    {
        auto platform = camera::make_camera_platform(false, fixture);
        camera::Config c;
        std::vector<camera::CaptureCandidate> candidates;
        bool rejected = false;
        try {
            platform->discover(c, candidates);
        } catch (const camera::ControlError &) {
            rejected = true;
        }
        g_assert_true(rejected);
        g_assert_true(candidates.empty());
    }
    reset(3);
    {
        auto platform = camera::make_camera_platform(false, fixture);
        bool rejected = false;
        try {
            platform->automatic(false);
        } catch (const camera::ControlError &e) {
            rejected = e.name == "BackendFailure" && !e.partial;
        }
        g_assert_true(rejected);
    }
    for (int failure : {4, 5}) {
        reset(failure);
        auto platform = camera::make_camera_platform(false, fixture);
        g_assert_cmpfloat(platform->exposure_limits().maximum_gain, ==, 8);
        g_assert_cmpfloat(platform->exposure().time_us, ==, 1000);
        bool rejected = false;
        try {
            platform->manual_exposure(1000, 2);
        } catch (const camera::ControlError &e) {
            rejected = e.name == (failure == 4 ? "OutOfRange" : "NotSupported") && !e.partial;
        }
        g_assert_true(rejected);
    }
    dlclose(library);
}
} // namespace
int main(int argc, char **argv)
{
    // Use the same fixtures alongside the executable in both sbuild and the
    // installed tests package; do not depend on a prior system installation.
    gchar *executable = g_canonicalize_filename(argv[0], nullptr);
    gchar *directory = g_path_get_dirname(executable);
    fixture_path = std::string(directory) + "/libfixture-camera-platform.so";
    bad_fixture_path = std::string(directory) + "/libfixture-camera-platform-bad.so";
    g_free(directory);
    g_free(executable);
    fixture = fixture_path.c_str();
    g_test_init(&argc, &argv, nullptr);
    g_test_add_func("/camera-service/platform/optional-and-invalid-loader", loader);
    g_test_add_func("/camera-service/platform/lifecycle-error-and-owned-data", lifecycle);
    return g_test_run();
}
