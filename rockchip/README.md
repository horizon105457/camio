# Rockchip CSI

The ISP30 build produces rkrobotcsisrc and its platform.so. Build against
the CamIO development package and the RK3588 6.33.0 ISP30 headers. The
target needs the matching 6.33.0 runtime and a sensor-specific IQ file.
Debian packaging revisions may change. Retest the control ABI before
updating the header and runtime bounds together.
This is a separate source package to avoid a vendor dependency for USB.
The alternate ISP39 development code is not built or installed for CM5.

For RK3576 use a clean checkout. Run `cd rockchip/isp39 && sh prepare.sh`
from the repository root before packaging. This stages the same CSI code,
build rules and copyright with separate ISP39 dependencies. Build with
the RK3576 6.33.0 headers. Install only the matching runtime under
/usr/lib/rkrobot/aiq/isp39. The two CSI packages own the same plugin paths
and conflict. There is no sensor IQ or manual exposure support in this
candidate. Verify the single-instance metadata layout against the target
kernel before deployment. Hardware capture has not been qualified.

Each target builds its own rk-camio-full metapackage. Keep the two ARM64
package sets separate. The ISP39 metapackage requires CamIO 0.6.8 or later
for automatic RGA core selection. Run `./check-debs.sh DIR isp39` from
the repository root for that set. The default remains isp30.
