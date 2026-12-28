#pragma once
#include <glib.h>
#include <stdint.h>

G_BEGIN_DECLS

/* Private platform SPI v2. Strings are borrowed for the duration of a call.
 * No C++ objects, exceptions, vendor types or pixel buffers cross this boundary. */
#define RKROBOT_CAMERA_PLATFORM_ABI 2
enum { RKROBOT_PLATFORM_FAILURE = 1, RKROBOT_PLATFORM_PARTIAL = 2,
       RKROBOT_PLATFORM_NOT_SUPPORTED = 3, RKROBOT_PLATFORM_OUT_OF_RANGE = 4 };
typedef struct {
    const char *backend, *sensor_entity, *capture_entity, *media_bus_info, *device;
    const char *iq_directory, *iq_file;
    uint32_t width, height, fps_n, fps_d, sensor_width, sensor_height;
} RkrobotCameraPlatformConfig;
typedef struct {
    const char *device, *sensor_entity, *capture_entity, *media_bus_info;
} RkrobotCameraPlatformCandidate;
typedef gboolean (*RkrobotCameraPlatformEmit)(const RkrobotCameraPlatformCandidate *, void *, GError **);
typedef struct {
    uint32_t minimum, maximum, step; /* All zero means no manual WB. */
} RkrobotCameraPlatformWbRange;
/* Effective native AE limits, not sensor register limits. All zero means
 * unavailable. Sensor gain is a linear multiplier; native steps are unknown. */
typedef struct {
    double minimum_time_us, maximum_time_us, minimum_gain, maximum_gain;
} RkrobotCameraPlatformExposureLimits;
/* Native algorithm-reported values, without a physical frame guarantee.
 * All zero means no valid result yet. Never echo the request here. */
typedef struct { double time_us, gain; } RkrobotCameraPlatformExposure;
typedef struct {
    uint32_t abi_version, struct_size;
    void *(*create)(GError **);
    void (*destroy)(void *);
    gboolean (*discover)(void *, const RkrobotCameraPlatformConfig *, RkrobotCameraPlatformEmit, void *, GError **);
    gboolean (*start)(void *, const RkrobotCameraPlatformConfig *, uint32_t *, uint32_t *, GError **);
    void (*stop)(void *);
    gboolean (*mode)(void *, gboolean, int32_t *, GError **); /* 0=unknown, 1=auto, 2=manual */
    gboolean (*temperature)(void *, uint32_t *); /* FALSE means not known. */
    gboolean (*automatic)(void *, gboolean, GError **);
    gboolean (*manual_white_balance)(void *, uint32_t, GError **);
    RkrobotCameraPlatformWbRange white_balance;
    gboolean (*exposure_limits)(void *, RkrobotCameraPlatformExposureLimits *, GError **);
    gboolean (*exposure)(void *, RkrobotCameraPlatformExposure *, GError **);
    gboolean (*manual_exposure)(void *, double, double, GError **);
} RkrobotCameraPlatformV2;
const RkrobotCameraPlatformV2 *rkrobot_camera_platform_get_v2(void);

G_END_DECLS
