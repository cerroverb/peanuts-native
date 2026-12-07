/* The leased panel's touchscreen (lease_touch.h). A C port of Azahar-Enhanced's DrmLeaseTouch (virtudude/azahar, branch drm-leasing, commit
 * d16299140, src/citra_qt/drm_lease/drm_lease_touch.cpp, GPLv2 or later): the same device search, grab and slot-0 reading, with MHGU Recomp's
 * changes (cerroverb/MHGURecomp-aarch64, third_party/azahar-drm-lease/drm_lease_touch.cpp): nodes opened with the openat system call, a log line
 * for a node that cannot be opened. The touch goes to a callback as the device's own 0..1 position in place of Azahar's EmuWindow, and its
 * swap/invert switches are left out: the caller turns the position by the panel's orientation. */
#include "lease_touch.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

#define LOG(...) fprintf(stderr, "[companion] touch: " __VA_ARGS__)

static struct {
    char device[256];
    lease_touch_fn fn;
    atomic_bool stop;
    pthread_t thread;
    bool running;
} T;

/* Started from Steam, the game has Steam's overlay library preloaded, whose open wrapper answers ENODEV for /dev/input nodes (Thor, 2026-11-21:
 * the touchscreens failed with "No such device" in a game while the same open worked from a shell): the system call itself, not libc's open */
static int open_input_node(const char *path) { return (int)syscall(SYS_openat, AT_FDCWD, path, O_RDONLY | O_NONBLOCK | O_CLOEXEC); }

static bool has_bit(const uint8_t *bits, unsigned bit) { return bits[bit / 8] & (1 << (bit % 8)); }

static bool is_direct_touch(int fd) {
    uint8_t props[INPUT_PROP_MAX / 8 + 1] = {0}, abs_bits[ABS_MAX / 8 + 1] = {0};
    if (ioctl(fd, EVIOCGPROP(sizeof props), props) < 0 || ioctl(fd, EVIOCGBIT(EV_ABS, sizeof abs_bits), abs_bits) < 0) return false;
    return has_bit(props, INPUT_PROP_DIRECT) && has_bit(abs_bits, ABS_MT_POSITION_X);
}

/* name set: the direct-touch device with that evdev name. name empty: the only direct-touch device; with several, a single one named like the
 * bottom screen, else none (no guessing). out: its node path */
static bool find_direct_touch(const char *name, char *out, size_t n) {
    enum { MAX = 16 };
    char paths[MAX][280], names[MAX][80];
    int count = 0;
    static char told[64][280];   // the nodes already logged as unreadable or not direct touch, once each
    static int ntold;
    DIR *dir = opendir("/dev/input");
    if (!dir) return false;
    for (struct dirent *e; (e = readdir(dir));) {
        if (strncmp(e->d_name, "event", 5)) continue;
        char path[280]; snprintf(path, sizeof path, "/dev/input/%s", e->d_name);
        int seen = 0; for (int i = 0; i < ntold && !seen; i++) seen = !strcmp(told[i], path);
        int fd = open_input_node(path);
        if (fd < 0) {
            if (!seen && ntold < 64) { snprintf(told[ntold++], sizeof told[0], "%s", path); LOG("cannot open %s: %s\n", path, strerror(errno)); }
            continue;
        }
        char dev_name[80] = "";
        ioctl(fd, EVIOCGNAME(sizeof dev_name - 1), dev_name);
        if (is_direct_touch(fd)) {
            if (count < MAX) { snprintf(paths[count], sizeof paths[0], "%s", path); snprintf(names[count], sizeof names[0], "%s", dev_name); count++; }
        } else if (strstr(dev_name, "touch") && !seen && ntold < 64) {
            snprintf(told[ntold++], sizeof told[0], "%s", path); LOG("%s ('%s') is not a direct-touch device\n", path, dev_name);
        }
        close(fd);
    }
    closedir(dir);
    int pick = -1;
    if (*name) {
        for (int i = 0; i < count && pick < 0; i++) if (!strcmp(names[i], name)) pick = i;
    } else if (count == 1) {
        pick = 0;
    } else {
        for (int i = 0; i < count; i++) if (strstr(names[i], "bottom")) { if (pick >= 0) { pick = -1; break; } pick = i; }
        if (pick < 0) LOG("%d touch devices found and none is unambiguous: set PEANUTS_DRM_LEASE_TOUCH\n", count);
    }
    if (pick < 0) return false;
    snprintf(out, n, "%s", paths[pick]);
    return true;
}

static int open_device(void) {
    char path[280];
    if (T.device[0] == '/') snprintf(path, sizeof path, "%s", T.device);
    else if (!find_direct_touch(strcmp(T.device, "auto") ? T.device : "", path, sizeof path)) return -1;
    int fd = open_input_node(path);
    if (fd < 0) return -1;
    if (ioctl(fd, EVIOCGRAB, 1) < 0) { LOG("EVIOCGRAB on %s failed: %s\n", path, strerror(errno)); close(fd); return -1; }
    char name[64] = "";
    ioctl(fd, EVIOCGNAME(sizeof name - 1), name);
    LOG("grabbed %s ('%s')\n", path, name);
    return fd;
}

/* Multitouch protocol B, slot 0 only (Azahar: the 3DS touchscreen is single-touch; here the page takes one finger the same way) */
static void read_loop(int fd) {
    struct input_absinfo ax = {0}, ay = {0};
    if (ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), &ax) < 0 || ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), &ay) < 0) { LOG("failed to read the axis ranges\n"); return; }
    float rx = (float)(ax.maximum - ax.minimum), ry = (float)(ay.maximum - ay.minimum);
    if (rx <= 0 || ry <= 0) { LOG("degenerate axis ranges\n"); return; }
    int slot = 0, raw_x = ax.value, raw_y = ay.value, tracking_id = -1;
    bool touching = false;
    while (!atomic_load(&T.stop)) {
        struct pollfd p = {fd, POLLIN, 0};
        int r = poll(&p, 1, 500);
        if (r < 0 && errno != EINTR) return;
        if (r <= 0 || !(p.revents & POLLIN)) { if (p.revents & (POLLERR | POLLHUP)) return; continue; }
        struct input_event ev[64];
        ssize_t bytes = read(fd, ev, sizeof ev);
        if (bytes < 0) { if (errno == EAGAIN || errno == EINTR) continue; LOG("read failed: %s\n", strerror(errno)); return; }
        for (size_t i = 0; i < (size_t)bytes / sizeof ev[0]; i++) {
            const struct input_event *e = &ev[i];
            if (e->type == EV_ABS) {
                if (e->code == ABS_MT_SLOT) slot = e->value;
                else if (slot == 0 && e->code == ABS_MT_TRACKING_ID) tracking_id = e->value;
                else if (slot == 0 && e->code == ABS_MT_POSITION_X) raw_x = e->value;
                else if (slot == 0 && e->code == ABS_MT_POSITION_Y) raw_y = e->value;
            } else if (e->type == EV_SYN && e->code == SYN_REPORT) {
                bool now = tracking_id >= 0;
                float nx = (raw_x - ax.minimum) / rx, ny = (raw_y - ay.minimum) / ry;
                if (now) { T.fn(true, nx, ny); touching = true; }
                else if (touching) { T.fn(false, nx, ny); touching = false; }
            }
        }
    }
}

static void *touch_thread(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "companion-touch");
    while (!atomic_load(&T.stop)) {
        int fd = open_device();
        if (fd < 0) {   // the device missing or not yet powered (across a suspend): looked for again
            struct timespec ts = {2, 0}; nanosleep(&ts, NULL);
            continue;
        }
        read_loop(fd);
        ioctl(fd, EVIOCGRAB, 0);
        close(fd);
        T.fn(false, 0, 0);
    }
    return NULL;
}

bool lease_touch_start(const char *device, lease_touch_fn fn) {
    snprintf(T.device, sizeof T.device, "%s", device);
    T.fn = fn;
    atomic_store(&T.stop, false);
    T.running = pthread_create(&T.thread, NULL, touch_thread, NULL) == 0;
    if (!T.running) LOG("no thread for the touchscreen\n");
    return T.running;
}

void lease_touch_stop(void) {
    if (!T.running) return;
    atomic_store(&T.stop, true);
    pthread_join(T.thread, NULL);
    T.running = false;
}
