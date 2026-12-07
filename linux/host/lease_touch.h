/* The touchscreen of a leased panel, read straight from its input device: no compositor delivers input for a panel it leased away. A C port of
 * Azahar-Enhanced's DrmLeaseTouch (virtudude/azahar, branch drm-leasing, commit d16299140, src/citra_qt/drm_lease/drm_lease_touch.cpp, GPLv2 or
 * later), with MHGU Recomp's openat change (cerroverb/MHGURecomp-aarch64, third_party/azahar-drm-lease/drm_lease_touch.cpp). */
#ifndef PN_LEASE_TOUCH_H
#define PN_LEASE_TOUCH_H

#include <stdbool.h>

/* A finger at nx, ny (0..1 over the device's axes, as the panel scans out) went down or moved (down true), or was lifted (down false) */
typedef void (*lease_touch_fn)(bool down, float nx, float ny);

/* Starts the reading thread. device: an evdev node path, an evdev device name, or "auto" (the only direct-touch device; with several, the one named
 * like the bottom screen). The device is grabbed (EVIOCGRAB) so the compositor stops seeing its events. A device that is missing is looked for
 * again every 2 s. */
bool lease_touch_start(const char *device, lease_touch_fn fn);
void lease_touch_stop(void);

#endif
