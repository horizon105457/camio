# Camera frame API

The public C ABI is `librkrobot-camera-api.so.3`. Use pkg-config with
`rkrobot-camera-api` (0.6). The installed headers cover source control,
frame identity, sensor data and NV12 layout. Build the single-frame reader
with the GStreamer app library and pass the absolute video socket path.

```sh
c++ -std=c++17 receive.cpp -o receive $(pkg-config --cflags --libs rkrobot-camera-api gstreamer-app-1.0)
./receive /run/camio/vio/video.sock dmabuf /etc/camio/calibration/vio/rig.yaml
```

Omit the rig argument for raw access. With a file the example checks its
SHA-256 against the first frame. The caller must still interpret its model
and geometry. Use `fd` only for shared-memory fixtures. Each consumer owns
its queue. This example selects the latest image and may skip IMU samples.
Continuous consumers must handle EOS, errors, timeouts and sequence gaps.
Invalidate state on a new stream epoch, geometry or calibration identity.

- Treat all shared frame data as read-only. Map with GST_MAP_READ.
  Use a private deep copy for changes. Hold the original sample through the
  completion of asynchronous hardware reads. Never outlive it with a raw FD.
- Select rkrobotunixfdsrc and register frame and sensor metadata before receiving.
  Use the video metadata to locate the visible planes. A DMA-BUF may include
  padding and a nonzero view offset. Keep the parent sample until all reads finish.
- Use (stream_id, stream_epoch, frame_id) as the frame key. CamIO extends
  the input offset across 32-bit wraps. The first ID can be nonzero. Check
  DISCONT as well as gaps: a reader can skip deliveries even with a continuous
  publisher. The monotonic timestamp records publication, not exposure.
  The V2 sensor metadata carries raw 32-bit exposure and IMU ticks in microseconds.
  Consumers handle wrapping, overlapping samples and session boundaries.
- The media udev rules grant the video group access to selected hardware nodes.
  No camera configuration, capture process or test executable is installed.
