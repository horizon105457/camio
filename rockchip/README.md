# Rockchip CSI

The ISP30 build produces rkrobotcsisrc and its platform.so. Build against
the CamIO development package and the RK3588 6.33.0 ISP30 headers. The
target needs the matching 6.33.0 runtime and a sensor-specific IQ file.
Debian packaging revisions may change. Retest the control ABI before
updating the header and runtime bounds together.
This is a separate source package to avoid a vendor dependency for USB.
The alternate ISP39 development code is not built or installed for CM5.
