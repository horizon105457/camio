// Selection/layout fixtures and a metadata G_FMT stub; no hardware or SDK calls.
#include "../devices.hpp"
#include <cerrno>
#include <cstdarg>
#include <glib.h>
#include <stdexcept>
#include <sys/ioctl.h>

static bool metadata_query_failure = false;
static unsigned metadata_queries = 0;
extern "C" int ioctl(int fd, unsigned long request, ...) noexcept
{
    if (fd != 12346 || request != VIDIOC_G_FMT || metadata_query_failure) {
        errno = EIO;
        return -1;
    }
    va_list args;
    va_start(args, request);
    auto *format = va_arg(args, v4l2_format *);
    va_end(args);
    ++metadata_queries;
    format->fmt.meta.dataformat = format->type == V4L2_BUF_TYPE_META_OUTPUT
                                      ? V4L2_META_FMT_RK_ISP1_PARAMS
                                      : V4L2_META_FMT_RK_ISP1_STAT_3A;
    format->fmt.meta.buffersize = format->type == V4L2_BUF_TYPE_META_OUTPUT ? 100 : 160;
    return 0;
}

static void metadata_layout()
{
    const camera::AiqMetadataLayout layout{100, 160};
    const camera::MetadataFormat params{V4L2_BUF_TYPE_META_OUTPUT, V4L2_META_FMT_RK_ISP1_PARAMS,
                                        100};
    const camera::MetadataFormat stats{V4L2_BUF_TYPE_META_CAPTURE, V4L2_META_FMT_RK_ISP1_STAT_3A,
                                       160};
    camera::verify_aiq_metadata(layout, params, stats);
    camera::verify_aiq_metadata({}, {}, {}); // ISP30's existing path remains untouched.
    for (unsigned kind = 0; kind < 8; ++kind) {
        auto p = params, s = stats;
        if (kind == 0)
            p.bytes += 8; // e.g. a kernel-added params tail
        if (kind == 1)
            s.bytes += 16;
        if (kind == 2)
            p.type = V4L2_BUF_TYPE_META_CAPTURE;
        if (kind == 3)
            s.format = V4L2_META_FMT_RK_ISP1_PARAMS;
        if (kind == 4)
            p.bytes = 0;
        if (kind == 5)
            s.bytes = 0;
        if (kind == 6) {
            p.bytes *= 2;
            s.bytes *= 2;
        }
        if (kind == 7) {
            p.bytes *= 4;
            s.bytes *= 4;
        }
        bool rejected = false;
        try {
            camera::verify_aiq_metadata(layout, p, s);
        } catch (const std::runtime_error &) {
            rejected = true;
        }
        g_assert_true(rejected);
    }
}
static void metadata_query()
{
    metadata_queries = 0;
    metadata_query_failure = false;
    auto params = camera::query_aiq_metadata(12346, true);
    auto stats = camera::query_aiq_metadata(12346, false);
    camera::verify_aiq_metadata({100, 160}, params, stats);
    g_assert_cmpuint(metadata_queries, ==, 2);
    metadata_query_failure = true;
    bool rejected = false;
    try {
        camera::query_aiq_metadata(12346, true);
    } catch (const std::runtime_error &) {
        rejected = true;
    }
    g_assert_true(rejected);
    g_assert_cmpuint(metadata_queries, ==, 2);
    metadata_query_failure = false;
}
int main(int argc, char **argv)
{
    g_test_init(&argc, &argv, nullptr);
    g_test_add_func("/camera-service/devices/metadata-layout", metadata_layout);
    g_test_add_func("/camera-service/devices/metadata-query", metadata_query);
    return g_test_run();
}
