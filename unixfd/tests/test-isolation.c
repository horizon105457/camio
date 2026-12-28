/* Test the actual UnixFD plugin with a finite shared-memory pool. No camera needed. */
#include <gst/allocators/allocators.h>
#include <gst/app/app.h>
#include <sys/stat.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

enum { CAPACITY = 8, LIMIT = 3, FRAMES = 64, READERS = 12 };
static const char *path = "isolation.sock";
static GstBufferPool *pool;
static GstAppSrc *source;
static GstAppSink *fast;
static guint64 seq;

static GstElement *start(const char *spec)
{
    g_autoptr(GError) error = NULL;
    GstElement *element = gst_parse_launch(spec, &error);
    g_assert_no_error(error);
    g_assert_cmpint(gst_element_set_state(element, GST_STATE_PLAYING), !=,
                    GST_STATE_CHANGE_FAILURE);
    return element;
}

static void stop(GstElement *element)
{
    gst_element_set_state(element, GST_STATE_NULL);
    gst_object_unref(element);
}

static GstBuffer *acquire(void)
{
    GstBufferPoolAcquireParams params = {.flags = GST_BUFFER_POOL_ACQUIRE_FLAG_DONTWAIT};
    GstBuffer *buffer = NULL;
    GstFlowReturn flow = gst_buffer_pool_acquire_buffer(pool, &buffer, &params);
    g_assert_true(flow == GST_FLOW_OK || flow == GST_FLOW_EOS);
    return buffer;
}

/* Count actual reusable slots, not just client-side samples or socket traffic. */
static void expect_free(guint expected)
{
    guint count = 0;
    gint64 end = g_get_monotonic_time() + 2 * G_USEC_PER_SEC;
    do {
        GstBuffer *slots[CAPACITY];
        count = 0;
        while (count < CAPACITY && (slots[count] = acquire()))
            ++count;
        for (guint i = 0; i < count; ++i)
            gst_buffer_unref(slots[i]);
        if (count == expected)
            return;
        g_usleep(2000);
    } while (g_get_monotonic_time() < end);
    g_assert_cmpuint(count, ==, expected);
}

static void push(struct stat *identity)
{
    GstBuffer *buffer = acquire();
    g_assert_nonnull(buffer);
    GST_BUFFER_OFFSET(buffer) = ++seq;
    g_assert_cmpuint(gst_buffer_fill(buffer, 0, &seq, sizeof(seq)), ==, sizeof(seq));
    if (identity) {
        GstMemory *memory = gst_buffer_peek_memory(buffer, 0);
        g_assert_cmpint(fstat(gst_fd_memory_get_fd(memory), identity), ==, 0);
    }
    GST_BUFFER_PTS(buffer) = seq * GST_MSECOND;
    g_assert_cmpint(gst_app_src_push_buffer(source, buffer), ==, GST_FLOW_OK);
}

/* Pace the test on the fast consumer, not a timing assumption about QEMU. */
static void transfer(guint count)
{
    for (guint i = 0; i < count; ++i) {
        push(NULL);
        g_autoptr(GstSample) sample = gst_app_sink_try_pull_sample(fast, 2 * GST_SECOND);
        g_assert_nonnull(sample);
        g_assert_cmpuint(GST_BUFFER_OFFSET(gst_sample_get_buffer(sample)), ==, seq);
        g_usleep(2000);
    }
}

static void latest_only(void)
{
    GstElement *pipeline = start("unixfdsrc socket-path=isolation.sock ! appsink name=slow "
                                 "max-buffers=1 drop=true sync=false enable-last-sample=false");
    GstAppSink *slow = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipeline), "slow"));
    guint64 previous = 0;
    for (guint i = 0; i < 8; ++i) {
        transfer(8);
        g_autoptr(GstSample) sample = gst_app_sink_try_pull_sample(slow, GST_SECOND);
        g_assert_nonnull(sample);
        guint64 current = GST_BUFFER_OFFSET(gst_sample_get_buffer(sample));
        g_assert_cmpuint(current, >, previous + 1);
        previous = current;
    }
    gst_object_unref(slow);
    stop(pipeline);
    transfer(1);
    g_print("PASS latest-only appsink: 64 fast frames, 8 slow pulls with gaps\n");
}

/* Once a sample is pulled, leaky queues cannot take it back. Check the
 * underlying bytes too: a premature reuse may keep the metadata intact. */
static void retained_samples(gboolean bounded)
{
    GstElement *pipeline = start("rkrobotunixfdsrc socket-path=isolation.sock ! appsink name=slow "
                                 "max-buffers=1 drop=true sync=false enable-last-sample=false");
    GstAppSink *slow = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipeline), "slow"));
    GstSample *held[CAPACITY];
    guint count = bounded ? LIMIT : CAPACITY;
    g_usleep(50000);
    for (guint i = 0; i < count; ++i) {
        transfer(1);
        held[i] = gst_app_sink_try_pull_sample(slow, GST_SECOND);
        g_assert_nonnull(held[i]);
    }
    if (bounded) {
        transfer(FRAMES);
        g_assert_null(gst_app_sink_try_pull_sample(slow, 20 * GST_MSECOND));
        expect_free(CAPACITY - LIMIT - 1);
    } else {
        expect_free(0);
    }
    for (guint i = 0; i < count; ++i) {
        GstBuffer *buffer = gst_sample_get_buffer(held[i]);
        guint64 stamp;
        g_assert_cmpuint(gst_buffer_extract(buffer, 0, &stamp, sizeof(stamp)), ==, sizeof(stamp));
        g_assert_cmpuint(stamp, ==, GST_BUFFER_OFFSET(buffer));
        gst_sample_unref(held[i]);
    }
    /* appsink may retain its last pulled sample until the next pull. */
    expect_free(CAPACITY - (bounded ? 2 : 1));
    transfer(1);
    GstSample *next = gst_app_sink_try_pull_sample(slow, GST_SECOND);
    g_assert_nonnull(next);
    g_assert_cmpuint(GST_BUFFER_OFFSET(gst_sample_get_buffer(next)), ==, seq);
    gst_sample_unref(next);
    gst_object_unref(slow);
    stop(pipeline);
    transfer(1);
    expect_free(CAPACITY - 1);
    g_print("PASS %u retained GstSamples: contents stable, same subscriber resumed after unref\n",
            count);
}

/* A controlled peer withholds RELEASE_BUFFER. recv discards the ancillary
 * descriptors; the sink must still honor the wire lifetime until release/EOF. */
static int connect_peer(void)
{
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    g_strlcpy(address.sun_path, path, sizeof(address.sun_path));
    g_assert_cmpint(connect(fd, (struct sockaddr *)&address, sizeof(address)), ==, 0);
    return fd;
}

static guint64 receive_command(int fd, guint32 type)
{
    guint32 header[2];
    guint64 body[256];
    g_assert_cmpint(recv(fd, header, sizeof(header), MSG_WAITALL), ==, sizeof(header));
    g_assert_cmpuint(header[0], ==, type);
    g_assert_cmpuint(header[1], >=, 8);
    g_assert_cmpuint(header[1], <=, sizeof(body));
    g_assert_cmpint(recv(fd, body, header[1], MSG_WAITALL), ==, header[1]);
    return body[0];
}

static void hold(gboolean bounded)
{
    int fd = connect_peer();
    receive_command(fd, 2); /* CAPS confirms registration. */
    if (!bounded) {
        transfer(CAPACITY);
        expect_free(0);
        g_usleep(100000);
        g_assert_null(acquire());
        close(fd);
        expect_free(CAPACITY - 1);
        transfer(FRAMES);
        g_print("PASS exhaustion: all 8 held, fast resumed 64 frames after EOF\n");
        return;
    }

    transfer(LIMIT);
    guint64 id = receive_command(fd, 0);
    for (int i = 1; i < LIMIT; ++i)
        receive_command(fd, 0);
    struct {
        guint32 command, length;
        guint64 id;
    } release = {1, 8, id};
    g_assert_cmpint(send(fd, &release, 5, MSG_NOSIGNAL), ==, 5);
    transfer(FRAMES);
    expect_free(CAPACITY - LIMIT - 1);
    struct pollfd pending = {.fd = fd, .events = POLLIN};
    g_assert_cmpint(poll(&pending, 1, 20), ==, 0);
    g_assert_cmpint(send(fd, ((char *)&release) + 5, 11, MSG_NOSIGNAL), ==, 11);
    expect_free(CAPACITY - LIMIT);
    transfer(1);
    receive_command(fd, 0);
    close(fd);
    expect_free(CAPACITY - 1);
    transfer(1);
    g_print("PASS bounded peer: 3 leases, 64 fast frames, split release, resume, EOF\n");
}

static void expect_clients(GstElement *sink, guint expected)
{
    gint64 end = g_get_monotonic_time() + 2 * G_USEC_PER_SEC;
    guint count;
    do {
        g_object_get(sink, "num-clients", &count, NULL);
        if (count == expected)
            return;
        g_usleep(2000);
    } while (g_get_monotonic_time() < end);
    g_assert_cmpuint(count, ==, expected);
}

static void expect_held(GstElement *publisher, gboolean expected)
{
    gboolean held = !expected;
    g_object_get(publisher, "has-outstanding", &held, NULL);
    g_assert_cmpint(held, ==, expected);
}

static void shared_frame(GstElement *publisher, gboolean disconnect)
{
    GstElement *pipes[READERS];
    GstAppSink *sinks[READERS];
    GstMemory *views[READERS];
    struct stat original;
    const int readers = disconnect ? 3 : READERS;
    int peer = -1;
    expect_clients(publisher, 0);
    for (int i = 0; i < readers; ++i) {
        pipes[i] = start("rkrobotunixfdsrc socket-path=isolation.sock ! appsink name=reader "
                         "enable-last-sample=false sync=false");
        sinks[i] = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(pipes[i]), "reader"));
        expect_clients(publisher, i + 1);
    }
    if (disconnect) {
        peer = connect_peer();
        receive_command(peer, 2);
    }
    expect_clients(publisher, readers + disconnect);
    expect_held(publisher, FALSE);
    push(&original);
    for (int i = 0; i < readers; ++i) {
        g_autoptr(GstSample) sample = gst_app_sink_try_pull_sample(sinks[i], GST_SECOND);
        g_assert_nonnull(sample);
        GstBuffer *buffer = gst_sample_get_buffer(sample);
        g_assert_cmpuint(GST_BUFFER_OFFSET(buffer), ==, seq);
        GstMemory *memory = gst_buffer_peek_memory(buffer, 0);
        g_assert_true(GST_MEMORY_IS_READONLY(memory));
        GstMapInfo map = GST_MAP_INFO_INIT;
        g_assert_false(gst_memory_map(memory, &map, GST_MAP_WRITE));
        int fd = gst_fd_memory_get_fd(memory);
        struct stat backing;
        g_assert_cmpint(fstat(fd, &backing), ==, 0);
        g_assert_true(original.st_dev == backing.st_dev);
        g_assert_true(original.st_ino == backing.st_ino);
        views[i] = gst_memory_ref(memory);
        g_autoptr(GstBuffer) copy = gst_buffer_copy_deep(buffer);
        guint64 edited = 0;
        g_assert_cmpuint(gst_buffer_fill(copy, 0, &edited, sizeof(edited)), ==, sizeof(edited));
    }
    expect_free(CAPACITY - 1);
    for (int i = 0; i < readers; ++i) {
        gst_object_unref(sinks[i]);
        stop(pipes[i]);
    }
    if (disconnect) {
        receive_command(peer, 0);
        close(peer);
    }
    for (int i = 1; i < readers; ++i)
        gst_memory_unref(views[i]);
    expect_clients(publisher, 1);
    expect_held(publisher, TRUE);
    expect_free(CAPACITY - 1);
    GstMapInfo map = GST_MAP_INFO_INIT;
    g_assert_true(gst_memory_map(views[0], &map, GST_MAP_READ));
    g_assert_cmpmem(map.data, sizeof(seq), &seq, sizeof(seq));
    gst_memory_unmap(views[0], &map);
    gst_memory_unref(views[0]);
    expect_clients(publisher, 0);
    expect_held(publisher, FALSE);
    expect_free(CAPACITY);
    g_print(
        "PASS shared frame: %d read-only views of sender storage%s, last release returns slot\n",
        readers, disconnect ? " plus peer EOF" : "");
}

/* A manager can keep the same listening socket across owner restarts. */
static void activation(void)
{
    path = "activation.sock";
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    struct sockaddr_un address = {.sun_family = AF_UNIX};
    g_strlcpy(address.sun_path, path, sizeof(address.sun_path));
    g_assert_cmpint(bind(fd, (struct sockaddr *)&address, sizeof(address)), ==, 0);
    g_assert_cmpint(listen(fd, 8), ==, 0);
    int peer = connect_peer();
    for (int i = 0; i < 2; ++i) {
        g_autofree char *spec =
            g_strdup_printf("appsrc is-live=true name=tx ! application/octet-stream ! "
                            "rkrobotunixfdsink listen-fd=%d name=pub socket-path=%s "
                            "sync=false async=false enable-last-sample=false",
                            fd, path);
        GstElement *pipeline = start(spec);
        g_autoptr(GstBus) bus = gst_element_get_bus(pipeline);
        g_autoptr(GstElement) publisher = gst_bin_get_by_name(GST_BIN(pipeline), "pub");
        source = GST_APP_SRC(gst_bin_get_by_name(GST_BIN(pipeline), "tx"));
        expect_clients(publisher, 1);
        push(NULL);
        receive_command(peer, 2);
        receive_command(peer, 0);
        if (!i) {
            g_assert_null(gst_bus_timed_pop_filtered(bus, 2200 * GST_MSECOND,
                                                     GST_MESSAGE_ELEMENT | GST_MESSAGE_ERROR));
            expect_free(CAPACITY - 1);
        }
        close(peer);
        expect_clients(publisher, 0);
        expect_free(CAPACITY);
        g_autoptr(GstMessage) idle = gst_bus_timed_pop_filtered(
            bus, 4 * GST_SECOND, GST_MESSAGE_ELEMENT | GST_MESSAGE_ERROR);
        g_assert_nonnull(idle);
        g_assert_true(gst_message_has_name(idle, "camio-idle"));
        if (!i)
            peer = connect_peer();
        gst_object_unref(source);
        stop(pipeline);
        g_assert_cmpint(access(path, F_OK), ==, 0);
    }
    for (int i = 0; i < 12; ++i) {
        g_autofree char *spec =
            g_strdup_printf("appsrc is-live=true ! rkrobotunixfdsink async=false listen-fd=%d", fd);
        stop(start(spec));
    }
    g_assert_cmpint(access(path, F_OK), ==, 0);
    close(fd);
    g_print("PASS inherited listener: live reader, idle exit, queued reconnect, second owner, 12 "
            "rapid stops\n");
}

int main(int argc, char **argv)
{
    gst_init(&argc, &argv);
    gboolean bounded = argc == 2 && !g_strcmp0(argv[1], "bounded");
    gboolean oversized = argc == 2 && !g_strcmp0(argv[1], "oversized");
    gst_shm_allocator_init_once();
    g_autoptr(GstAllocator) allocator = gst_shm_allocator_get();
    pool = gst_buffer_pool_new();
    GstStructure *config = gst_buffer_pool_get_config(pool);
    gst_buffer_pool_config_set_allocator(config, allocator, NULL);
    gst_buffer_pool_config_set_params(config, NULL, 256, CAPACITY, CAPACITY);
    g_assert_true(gst_buffer_pool_set_config(pool, config));
    g_assert_true(gst_buffer_pool_set_active(pool, TRUE));
    expect_free(CAPACITY);
    const char *names[] = {"unixfdsink", "unixfdsrc", "rkrobotunixfdsink", "rkrobotunixfdsrc"};
    for (guint i = 0; i < G_N_ELEMENTS(names); ++i) {
        g_autoptr(GstElement) el = gst_element_factory_make(names[i], NULL);
        g_assert_nonnull(el);
        GstPluginFeature *factory = GST_PLUGIN_FEATURE(gst_element_get_factory(el));
        g_assert_cmpstr(gst_plugin_feature_get_plugin_name(factory), ==,
                        i < 2 ? "unixfd" : "rkrobotunixfd");
    }

    g_autofree char *spec = g_strconcat(
        "appsrc name=tx format=time is-live=true ! application/octet-stream ! ",
        bounded || oversized ? "rkrobotunixfdsink " : "unixfdsink ",
        "name=publisher socket-path=isolation.sock sync=false async=false enable-last-sample=false",
        oversized ? " max-inflight=8" : "", NULL);
    g_print("Transport case: %s\n", argv[1]);
    GstElement *sender = start(spec);
    source = GST_APP_SRC(gst_bin_get_by_name(GST_BIN(sender), "tx"));
    push(NULL);
    g_usleep(50000);
    GstElement *receiver = start("unixfdsrc socket-path=isolation.sock ! appsink name=fast "
                                 "sync=false enable-last-sample=false");
    fast = GST_APP_SINK(gst_bin_get_by_name(GST_BIN(receiver), "fast"));
    g_usleep(50000);
    transfer(1);
    expect_free(CAPACITY - 1);
    latest_only();
    expect_free(CAPACITY - 1);
    retained_samples(bounded);
    for (int cycle = 0; cycle < 3; cycle++)
        hold(bounded);
    gst_object_unref(fast);
    stop(receiver);
    expect_free(CAPACITY);
    if (bounded) {
        g_autoptr(GstElement) publisher = gst_bin_get_by_name(GST_BIN(sender), "publisher");
        shared_frame(publisher, FALSE);
        shared_frame(publisher, TRUE);
    }
    gst_object_unref(source);
    stop(sender);
    if (bounded)
        activation();
    g_assert_true(gst_buffer_pool_set_active(pool, FALSE));
    gst_object_unref(pool);
    g_print("PASS all 8 slots returned before publisher shutdown\n");
    return 0;
}
