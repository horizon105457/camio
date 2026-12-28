#ifndef RKROBOT_CAMERA_SENSOR_FRAME_H
#define RKROBOT_CAMERA_SENSOR_FRAME_H
#include <gst/gst.h>
G_BEGIN_DECLS
#define RKROBOT_SENSOR_FRAME_META_NAME "RkrobotSensorFrameMetaV2"
#define RKROBOT_CAPTURE_IDENTITY_META_NAME "RkrobotCaptureIdentityMetaV1"
#define RKROBOT_SENSOR_MAX_IMU_SAMPLES 64u
/* These are raw signed sensor counts. Vendor scale factors are retained, but
 * their physical units/calibration have not been qualified as SI units. */
typedef struct {
    guint32 device_time_us;
    gint16 acceleration_raw[3];
    gint16 angular_velocity_raw[3];
} RkrobotImuSample;
typedef enum { RKROBOT_SENSOR_SCALE_VENDOR_UNVERIFIED = 1 } RkrobotSensorScaleUnits;
typedef struct {
    guint32 exposure_start_us, exposure_end_us;
    gdouble acceleration_scale, angular_velocity_scale;
    RkrobotSensorScaleUnits scale_units;
    guint32 imu_count;
    const RkrobotImuSample *imu;
} RkrobotSensorFrame;
/* Raw uint32 device times are copied without extension, ordering or alignment.
 * Frame identity and epoch live in the same buffer's ordinary camera FrameMeta.
 * Sensor wire V2: 32-byte header + 16 bytes per IMU sample, little endian.
 * add copies this small sensor payload; read returns storage borrowed from the
 * GstBuffer. No process pointer or C struct padding is serialized. */
const GstMetaInfo *rkrobot_sensor_frame_meta_register(void);
gboolean rkrobot_sensor_frame_meta_add(GstBuffer *buffer, const RkrobotSensorFrame *frame,
                                       GError **error);
gboolean rkrobot_sensor_frame_meta_read(GstBuffer *buffer, RkrobotSensorFrame *frame,
                                        GError **error);
/* Internal capture association retained through GstVideoDecoder's native input
 * frame/meta copying. The source consumes this meta before public delivery. */
typedef struct {
    guint64 sequence, pts, duration;
} RkrobotCaptureIdentity;
const GstMetaInfo *rkrobot_capture_identity_meta_register(void);
gboolean rkrobot_capture_identity_meta_add(GstBuffer *buffer,
                                           const RkrobotCaptureIdentity *identity, GError **error);
gboolean rkrobot_capture_identity_meta_read(GstBuffer *buffer, RkrobotCaptureIdentity *identity,
                                            GError **error);
G_END_DECLS
#endif
