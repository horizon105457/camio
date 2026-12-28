// One-frame integration example, not a performance tester or reconnect worker.
// Compile with rkrobot-camera-api, gstreamer-app/video/allocators-1.0.
#include <rkrobot/frame-meta.h>
#include <rkrobot/sensor-frame.h>
#include <rkrobot/video-layout.h>
#include <gst/app/gstappsink.h>
#include <gst/allocators/allocators.h>
#include <gst/video/video.h>
#include <cstdio>
#include <algorithm>
#include <cstring>
#include <memory>
#include <stdexcept>

static void require(bool ok, const char *message)
{
    if (!ok)
        throw std::runtime_error(message);
}
struct Pipeline {
    GstElement *value = gst_pipeline_new("camera-consumer");
    ~Pipeline()
    {
        gst_element_set_state(value, GST_STATE_NULL);
        gst_object_unref(value);
    }
    GstElement *add(const char *factory)
    {
        auto *element = gst_element_factory_make(factory, nullptr);
        require(element, "required GStreamer receiver factory absent");
        gst_bin_add(GST_BIN(value), element);
        return element;
    }
};

int main(int argc, char **argv)
{
    if ((argc < 2 || argc > 4) || argv[1][0] != '/' ||
        (argc >= 3 && std::strcmp(argv[2], "fd") && std::strcmp(argv[2], "dmabuf"))) {
        std::fprintf(stderr, "Usage: receive /ABSOLUTE/VIDEO_SOCKET [dmabuf|fd [RIG_FILE]]\n"
                             "Default dmabuf requires hardware frame memory; fd explicitly permits "
                             "ordinary shared memory.\n");
        return 2;
    }
    const bool require_dma = argc == 2 || !std::strcmp(argv[2], "dmabuf");
    gst_init(nullptr, nullptr);
    rkrobot_camera_frame_meta_register();
    const GstMetaInfo *sensor_type = rkrobot_sensor_frame_meta_register();
    gst_video_meta_get_info(); // Register native VideoMeta deserialization before receiving.
    try {
        Pipeline pipeline;
        auto *source = pipeline.add("rkrobotunixfdsrc");
        auto *sink = pipeline.add("appsink");
        g_object_set(source, "socket-path", argv[1], nullptr);
        g_object_set(sink, "max-buffers", 1u, "drop", TRUE, "sync", FALSE,
                     "enable-last-sample", FALSE, nullptr);
        require(gst_element_link(source, sink), "cannot link native receiver");
        require(gst_element_set_state(pipeline.value, GST_STATE_PLAYING) !=
                    GST_STATE_CHANGE_FAILURE,
                "receiver could not start");
        using Sample = std::unique_ptr<GstSample, decltype(&gst_sample_unref)>;
        Sample sample(gst_app_sink_try_pull_sample(GST_APP_SINK(sink), 8 * GST_SECOND),
                      gst_sample_unref);
        if (!sample) {
            auto *bus = gst_element_get_bus(pipeline.value);
            auto *message = gst_bus_pop_filtered(
                bus, static_cast<GstMessageType>(GST_MESSAGE_ERROR | GST_MESSAGE_EOS));
            if (message && GST_MESSAGE_TYPE(message) == GST_MESSAGE_ERROR) {
                GError *error = nullptr;
                gst_message_parse_error(message, &error, nullptr);
                std::fprintf(stderr, "GStreamer: %s\n", error->message);
                g_error_free(error);
            }
            if (message)
                gst_message_unref(message);
            gst_object_unref(bus);
            throw std::runtime_error("no frame: inspect endpoint, access, source status or EOS; "
                                     "pull wait limited to 8s");
        }
        auto *buffer = gst_sample_get_buffer(sample.get());
        GstVideoInfo info;
        const gchar *reason = nullptr;
        const bool valid = rkrobot_camera_nv12_layout_check(
            buffer, gst_sample_get_caps(sample.get()), require_dma, &info, &reason);
        require(valid, reason ? reason : "invalid native frame layout");
        auto *video = gst_buffer_get_video_meta(buffer);
        RkrobotCameraFrame frame{};
        GError *error = nullptr;
        if (!rkrobot_camera_frame_meta_read(buffer, &frame, &error)) {
            std::fprintf(stderr, "frame identity: %s\n", error ? error->message : "missing");
            g_clear_error(&error);
            throw std::runtime_error("incompatible public frame identity");
        }
        if (argc == 4) {
            g_autofree gchar *bytes = nullptr;
            gsize size;
            require(frame.calibration_sha256 && g_file_get_contents(argv[3], &bytes, &size, nullptr),
                    "no bound calibration or unreadable file");
            g_autofree gchar *hash = g_compute_checksum_for_data(
                G_CHECKSUM_SHA256, reinterpret_cast<const guchar *>(bytes), size);
            require(!std::strcmp(hash, frame.calibration_sha256), "calibration changed");
            // Parse these same bytes once per epoch before using the calibration.
        }
        std::printf("stream=%s epoch=%s frame=%" G_GUINT64_FORMAT " memories=%u NV12=%ux%u\n",
                    frame.stream_id, frame.stream_epoch, frame.frame_id,
                    gst_buffer_n_memory(buffer), video->width, video->height);
        if (gst_buffer_get_meta(buffer, sensor_type->api)) {
            RkrobotSensorFrame sensor{};
            require(rkrobot_sensor_frame_meta_read(buffer, &sensor, &error),
                    "invalid associated sensor payload");
            std::printf("bound IMU samples=%u exposure-device-us=%" G_GUINT32_FORMAT
                        " units=raw-counts/vendor-unverified; same sample lifetime\n",
                        sensor.imu_count, sensor.exposure_start_us);
        }
        // Resolve each plane's logical GstBuffer range into native memories.
        // FD offset is memory base + skip, NOT VideoMeta offset + every FD base.
        // A hardware importer must explicitly support the resulting segment set;
        // this example does not claim DMA import, merge memories or map pixels.
        for (guint plane = 0; plane < video->n_planes; ++plane) {
            const gsize rows = GST_VIDEO_INFO_COMP_HEIGHT(&info, plane);
            const gsize row_bytes = (gsize)GST_VIDEO_INFO_COMP_WIDTH(&info, plane) *
                                    GST_VIDEO_INFO_COMP_PSTRIDE(&info, plane);
            gsize left = (rows - 1) * video->stride[plane] + row_bytes, skip = 0;
            guint first = 0, count = 0;
            require(
                gst_buffer_find_memory(buffer, video->offset[plane], left, &first, &count, &skip),
                "native plane mapping failed");
            std::printf("plane=%u stride=%d buffer-offset=%zu segments=%u\n", plane,
                        video->stride[plane], video->offset[plane], count);
            for (guint index = first; index < first + count; ++index) {
                auto *memory = gst_buffer_peek_memory(buffer, index);
                gsize base = 0;
                const gsize size = gst_memory_get_sizes(memory, &base, nullptr);
                const gsize bytes = std::min(left, size - skip);
                std::printf(" memory=%u kind=%s borrowed-fd=%d fd-offset=%zu bytes=%zu\n", index,
                            gst_is_dmabuf_memory(memory) ? "DMABuf" : "FD",
                            gst_fd_memory_get_fd(memory), base + skip, bytes);
                left -= bytes;
                skip = 0;
            }
        }
        // Keep BOTH sample and unixfd connection alive until the actual job/fence
        // completes. On disconnect the publisher can release its buffer lease;
        // a sample/FD reference alone does not prevent source-pool reuse.
        // Drain/cancel asynchronous work before intentional receiver teardown.
        // Never close borrowed FDs or add a prefetch queue around this sample.
        return 0;
    } catch (const std::exception &error) {
        std::fprintf(stderr, "receive: %s\n", error.what());
        return 1;
    }
}
