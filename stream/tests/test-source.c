#include <fcntl.h>
#include <linux/dma-heap.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <gst/app/gstappsrc.h>
#include <gst/video/video.h>
#include <gst/allocators/gstdmabuf.h>
#include <rkrobot/frame-meta.h>
#include <glib-unix.h>
#include <string.h>

enum { WIDTH = 320, HEIGHT = 240, BYTES = WIDTH * HEIGHT * 3 / 2 };
/* GstBufferPool returns storage only after the last publisher-side reference,
 * including the UnixFD transport's per-client leases, has been released. */
typedef struct {
    GstBufferPool parent;
    int heap;
    GstAllocator *allocator;
    gint occupied;
    guint allocations;
} DmaPool;
typedef GstBufferPoolClass DmaPoolClass;
G_DEFINE_TYPE(DmaPool, dma_pool, GST_TYPE_BUFFER_POOL)

static GstFlowReturn allocate(GstBufferPool *pool, GstBuffer **out,
                              GstBufferPoolAcquireParams *params)
{
    DmaPool *p = (DmaPool *)pool;
    struct dma_heap_allocation_data req = {.len = BYTES, .fd_flags = O_RDWR | O_CLOEXEC};
    if (ioctl(p->heap, DMA_HEAP_IOCTL_ALLOC, &req) < 0)
        return GST_FLOW_ERROR;
    *out = gst_buffer_new();
    gst_buffer_append_memory(*out, gst_dmabuf_allocator_alloc(p->allocator, req.fd, BYTES));
    p->allocations++;
    return GST_FLOW_OK;
}

static GQuark lease;
static void recycle(GstBufferPool *pool, GstBuffer *buffer)
{
    if (gst_mini_object_steal_qdata(GST_MINI_OBJECT(buffer), lease))
        g_atomic_int_add(&((DmaPool *)pool)->occupied, -1);
    GST_BUFFER_POOL_CLASS(dma_pool_parent_class)->release_buffer(pool, buffer);
}

static void dispose(GObject *object)
{
    DmaPool *p = (DmaPool *)object;
    if (p->heap >= 0) {
        close(p->heap);
        p->heap = -1;
    }
    gst_clear_object(&p->allocator);
    G_OBJECT_CLASS(dma_pool_parent_class)->dispose(object);
}

static void dma_pool_class_init(DmaPoolClass *klass)
{
    klass->alloc_buffer = allocate;
    klass->release_buffer = recycle;
    G_OBJECT_CLASS(klass)->dispose = dispose;
    lease = g_quark_from_static_string("camio-pool-lease");
}

static void dma_pool_init(DmaPool *p)
{
    p->heap = open("/dev/dma_heap/system", O_RDWR | O_CLOEXEC);
    if (p->heap < 0)
        g_error("open DMA heap: %s", g_strerror(errno));
    p->allocator = gst_dmabuf_allocator_new();
}

typedef struct {
    DmaPool *pool;
    GstAppSrc *source;
    gchar *epoch;
    guint64 sequence;
    guint64 misses;
    gboolean trace;
    GMainLoop *loop;
    gboolean failed;
} Fixture;

static gboolean publish(gpointer data)
{
    Fixture *f = data;
    GstBuffer *buffer = NULL;
    GstBufferPoolAcquireParams params = {.flags = GST_BUFFER_POOL_ACQUIRE_FLAG_DONTWAIT};
    guint64 sequence = f->sequence++;
    gint occupied = g_atomic_int_get(&f->pool->occupied);
    GstFlowReturn flow = gst_buffer_pool_acquire_buffer(GST_BUFFER_POOL(f->pool), &buffer, &params);
    if (flow == GST_FLOW_EOS)
        f->misses++;
    if (f->trace)
        g_print("tick %" G_GUINT64_FORMAT " %d %" G_GUINT64_FORMAT "\n", sequence, occupied,
                f->misses);
    if (flow == GST_FLOW_EOS)
        return G_SOURCE_CONTINUE;
    if (flow != GST_FLOW_OK)
        g_error("pool acquisition failed: %s", gst_flow_get_name(flow));
    gst_mini_object_set_qdata(GST_MINI_OBJECT(buffer), lease, GINT_TO_POINTER(1), NULL);
    g_atomic_int_inc(&f->pool->occupied);
    GstMapInfo map;
    if (!gst_buffer_map(buffer, &map, GST_MAP_WRITE))
        g_error("cannot write fixture frame");
    memset(map.data, 32 + sequence % 180, WIDTH * HEIGHT);
    memset(map.data + WIDTH * HEIGHT, 128, WIDTH * HEIGHT / 2);
    gst_buffer_unmap(buffer, &map);
    gst_buffer_add_video_meta(buffer, GST_VIDEO_FRAME_FLAG_NONE, GST_VIDEO_FORMAT_NV12, WIDTH,
                              HEIGHT);
    guint64 now = g_get_monotonic_time() * GST_USECOND;
    RkrobotCameraFrame identity = {"fixture",     f->epoch,    sequence, "test-v1",
                                   "publication", "monotonic", now, NULL};
    if (!rkrobot_camera_frame_meta_add(buffer, &identity, NULL))
        g_error("cannot add identity");
    GST_BUFFER_OFFSET(buffer) = sequence;
    GST_BUFFER_PTS(buffer) = now;
    GST_BUFFER_DURATION(buffer) = GST_SECOND / 25;
    if (gst_app_src_push_buffer(f->source, buffer) != GST_FLOW_OK)
        g_error("publish failed");
    return G_SOURCE_CONTINUE;
}

static gboolean bus_message(GstBus *bus, GstMessage *msg, gpointer data)
{
    Fixture *f = data;
    if (GST_MESSAGE_TYPE(msg) == GST_MESSAGE_ERROR) {
        GError *error = NULL;
        gst_message_parse_error(msg, &error, NULL);
        g_printerr("%s: %s\n", GST_OBJECT_NAME(GST_MESSAGE_SRC(msg)), error->message);
        g_error_free(error);
        f->failed = TRUE;
        g_main_loop_quit(f->loop);
    }
    return G_SOURCE_CONTINUE;
}

static gboolean stop(gpointer loop)
{
    g_main_loop_quit(loop);
    return G_SOURCE_CONTINUE;
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    if (argc != 2 && argc != 3)
        return 2;
    guint64 capacity = 8;
    if (argc == 3 && !g_ascii_string_to_unsigned(argv[2], 10, 2, 256, &capacity, NULL))
        return 2;
    Fixture f = {.pool = g_object_new(dma_pool_get_type(), NULL),
                 .trace = g_getenv("CAMIO_POOL_TRACE") != NULL};
    GstBufferPool *pool = GST_BUFFER_POOL(f.pool);
    GstStructure *config = gst_buffer_pool_get_config(pool);
    gst_buffer_pool_config_set_params(config, NULL, BYTES, capacity, capacity);
    if (!gst_buffer_pool_set_config(pool, config) || !gst_buffer_pool_set_active(pool, TRUE))
        g_error("cannot activate fixed DMA pool");
    g_print("allocated %u\n", f.pool->allocations);
    f.epoch = g_uuid_string_random();
    rkrobot_camera_frame_meta_register();
    GError *error = NULL;
    GstElement *pipeline = gst_parse_launch(
        "appsrc name=tx format=time is-live=true ! "
        "video/x-raw,format=NV12,width=320,height=240,framerate=25/1 ! rkrobotunixfdsink "
        "name=pub enable-last-sample=false sync=false async=false",
        &error);
    if (error)
        g_error("%s", error->message);
    f.source = GST_APP_SRC(gst_bin_get_by_name(GST_BIN(pipeline), "tx"));
    GstElement *sink = gst_bin_get_by_name(GST_BIN(pipeline), "pub");
    /* The pool stress harness deliberately permits exhaustion with a holder. */
    g_object_set(sink, "socket-path", argv[1], "max-inflight", (guint)capacity, NULL);
    gst_element_set_start_time(pipeline, GST_CLOCK_TIME_NONE);
    gst_element_set_base_time(pipeline, 0);
    f.loop = g_main_loop_new(NULL, FALSE);
    GstBus *bus = gst_element_get_bus(pipeline);
    guint watch = gst_bus_add_watch(bus, bus_message, &f);
    guint term = g_unix_signal_add(SIGTERM, stop, f.loop);
    guint interrupt = g_unix_signal_add(SIGINT, stop, f.loop);
    guint timer = g_timeout_add(40, publish, &f);
    if (gst_element_set_state(pipeline, GST_STATE_PLAYING) == GST_STATE_CHANGE_FAILURE) {
        GstMessage *msg = gst_bus_pop_filtered(bus, GST_MESSAGE_ERROR);
        if (msg) {
            bus_message(bus, msg, &f);
            gst_message_unref(msg);
        } else {
            g_printerr("cannot start test pipeline\n");
        }
        f.failed = TRUE;
    } else {
        g_main_loop_run(f.loop);
    }
    g_source_remove(timer);
    g_source_remove(interrupt);
    g_source_remove(term);
    g_source_remove(watch);
    gst_object_unref(bus);
    gst_element_set_state(pipeline, GST_STATE_NULL);
    gst_object_unref(sink);
    gst_object_unref(f.source);
    gst_object_unref(pipeline);
    gst_buffer_pool_set_active(pool, FALSE);
    g_print("final allocations=%u occupied=%d\n", f.pool->allocations,
            g_atomic_int_get(&f.pool->occupied));
    gst_object_unref(pool);
    g_free(f.epoch);
    g_main_loop_unref(f.loop);
    return f.failed ? 1 : 0;
}
