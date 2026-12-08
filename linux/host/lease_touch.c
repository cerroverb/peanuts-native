/* The leased panel's touchscreen (lease_touch.h), on dslease's evdev reader (linux/third_party/dslease, MIT): found by its device name and grabbed.
 * Here: a thread that hands each change of the first finger to the callback, and looks for the device again every 2 s while it is missing (across a
 * suspend). */
#include "lease_touch.h"

#include <dslease.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static struct {
    char device[256];
    lease_touch_fn fn;
    atomic_bool stop;
    pthread_t thread;
    bool running;
} T;

/* the device's events until it goes away or the thread is stopped */
static void read_loop(struct dsl_touch *touch) {
    struct dsl_touch_point point;
    while (!atomic_load(&T.stop)) {
        struct pollfd p = {dsl_touch_fd(touch), POLLIN, 0};
        if (poll(&p, 1, 500) <= 0) continue;
        if (p.revents & (POLLERR | POLLHUP)) return;
        if (dsl_touch_read(touch, &point)) T.fn(point.down, point.x, point.y);
    }
}

static void *touch_thread(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "companion-touch");
    while (!atomic_load(&T.stop)) {
        struct dsl_touch *touch = dsl_touch_open(T.device);
        if (!touch) {
            struct timespec ts = {2, 0};
            nanosleep(&ts, NULL);
            continue;
        }
        read_loop(touch);
        dsl_touch_close(touch);
        T.fn(false, 0, 0);
    }
    return NULL;
}

bool lease_touch_start(const char *device, lease_touch_fn fn) {
    snprintf(T.device, sizeof T.device, "%s", strcmp(device, "auto") ? device : "bottom_touchscreen");
    T.fn = fn;
    atomic_store(&T.stop, false);
    T.running = pthread_create(&T.thread, NULL, touch_thread, NULL) == 0;
    if (!T.running) fprintf(stderr, "[companion] touch: no thread for the touchscreen\n");
    return T.running;
}

void lease_touch_stop(void) {
    if (!T.running) return;
    atomic_store(&T.stop, true);
    pthread_join(T.thread, NULL);
    T.running = false;
}
