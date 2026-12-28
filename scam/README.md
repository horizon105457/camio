# SCAM 双目与 IMU 源

`rkrobotscamsrc` 独立完成采集、MPP 解码和传感器元数据解析，安装后不会自动采集。
使用 Noble 的 V4L2 插件，首帧与 32 位序号回绕需在目标机核验。

## USB 采集节点选择

`device` 接受绝对路径或 POSIX 文件名通配符。例如 `/dev/video2`、`/dev/video*`、`/dev/v4l/by-id/*-video-index0`，以及固定接线时的精确 by-path 路径。插件直接展开路径，不执行 shell。模块按 USB VID/PID 32e4:e234、UVC 采集及 streaming 能力、4000×1200 MJPEG 模式筛选。多个别名指向同一设备号时视为同一节点。零匹配或多个合格节点时拒绝选择；两台同型号模组同时接入时，可指定包含序列号的完整 by-id 路径。

每个源对象在首次解析时选定一个节点，曝光、增益、白平衡和视频采集共用该选择。新的采集实例重新枚举。路径选择不负责唤醒消费者或恢复定位；热插拔恢复另行板验。

## 数据契约

source.properties的原生属性名是device、width、height、fps-n、fps-d；当前模式数值固定，不接受未验证的60fps或其他布局。device应使用稳定by-id路径。启动取出并释放最先收到的2帧，其后只检查安全解析必需的前缀、descriptor、长度和布局；无法解析时报管线错误。曝光时序、IMU顺序/重复/重叠及原始测量极值不作拒收条件，按包原样交付。启动控件可留空，也可同时给出 `exposure_uvc_code`、`gain_uvc_code` 和
`white_balance_temperature_kelvin`。后端在首帧后锁定手动曝光和白平衡，按设备范围验证并核对写入回读。
曝光和增益采用原生 UVC 码，白平衡采用 Kelvin。

输出为一个GstBuffer：3840×1200 NV12、multiview-mode=side-by-side、views=2。左右目各1920×1200；VideoMeta保留MPP实际stride/plane offset，在Y/UV各加160列偏移。完整DMA-BUF仍包含条带，条带不属于有效像素；引用父buffer直到所有支路释放。像素无CPU裁剪或复制。采集压缩包的MPP输入复制、15KiB可缓存元数据暂存和小型传感器meta序列化仍存在。

V4L2源probe只附原始sequence/PTS/duration的轻量CaptureIdentity meta，由MPP/GstVideoDecoder原生帧关联携带；解码后必须精确保留PTS，否则失败。公开offset恢复该原始sequence，未重编号；内部capture meta不进入公开帧组。新开流重置解析状态。原生MPP池继续负责像素分配，不虚构32槽保证；持帧与资源预算必须在正式并发测试中核对。

`test-view`通过真实GstHarness/GstBaseTransform链注入memfd模拟DMA-BUF，检查两帧启动冲刷、第三帧PTS/DTS/duration与原序号、左右视图偏移、绑定传感器字段，以及停止过滤器后持有输出仍保留父缓冲的生命周期。它不打开相机或MPP设备，不证明真实DMA导入或硬解码。自定义输出缓冲在prepare阶段显式复制完整时间信息，不能依赖已被覆盖的默认prepare调用copy_metadata。

该夹具还覆盖原逻辑范围充足、仅实际分配有余量和分配余量不足三种情况，检查同一 FD 的内存共享及原生 VideoMeta 序列化往返。
