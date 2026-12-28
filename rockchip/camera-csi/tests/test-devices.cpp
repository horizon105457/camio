#include "../devices.hpp"
#include <glib.h>
static const camera::CaptureCandidate first{"csi", "/dev/video41", "sensor-a", "rkisp_mainpath",
                                            "isp-a"};
static const camera::CaptureCandidate second{"csi", "/dev/video42", "sensor-b", "rkisp_mainpath",
                                             "isp-b"};
static void selection()
{
    camera::Config c;
    auto chosen = camera::choose_capture(c, {first});
    g_assert_cmpstr(chosen.device.c_str(), ==, "/dev/video41");
    c.sensor_entity = "sensor-b";
    chosen = camera::choose_capture(c, {first, second});
    g_assert_cmpstr(chosen.device.c_str(), ==, "/dev/video42");
}
static void rejects()
{
    camera::Config c;
    for (const auto &candidates :
         {std::vector<camera::CaptureCandidate>{},
          {first, second},
          std::vector<camera::CaptureCandidate>{{"uvc", "/dev/video20", {}, {}, {}}}}) {
        bool rejected = false;
        try {
            camera::choose_capture(c, candidates);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        g_assert_true(rejected);
    }
    c.sensor_entity = "missing";
    bool rejected = false;
    try {
        camera::choose_capture(c, {first});
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    g_assert_true(rejected);
}
int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, nullptr);
    g_test_add_func("/camera-csi/devices/select", selection);
    g_test_add_func("/camera-csi/devices/reject", rejects);
    return g_test_run();
}
