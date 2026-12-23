/*
 * test_scrl_bus_watch.cpp — host tests for the bus watch of the BLE board
 * (ble-board/main/scrl_bus_watch.h).
 * Build + run: make -C test check
 */

#include <stdio.h>

#include "scrl_bus_watch.h"

static int g_pass = 0;
static int g_fail = 0;

#define CHECK(cond, ...)                                                        \
    do {                                                                        \
        if (cond) {                                                             \
            g_pass++;                                                           \
        } else {                                                                \
            g_fail++;                                                           \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__);                       \
            printf(__VA_ARGS__);                                                \
            printf("\n");                                                       \
        }                                                                       \
    } while (0)

// Feed one frame every step ms from `from` to `to` (both included).
static void feed(ScrlBusWatch *w, uint32_t from, uint32_t to, uint32_t step) {
    for (uint32_t t = from; t - from <= to - from; t += step) scrl_bus_watch_frame(w, t);
}

static void test_watch(uint32_t base) {
    ScrlBusWatch w = {};
    CHECK(!scrl_bus_watch_ok(&w, base), "no frame yet: not complete");
    scrl_bus_watch_frame(&w, base);
    CHECK(!scrl_bus_watch_ok(&w, base), "one frame: not complete");
    feed(&w, base + 10, base + SCRL_BUS_WATCH_MS - 10, 10);
    CHECK(!scrl_bus_watch_ok(&w, base + SCRL_BUS_WATCH_MS - 10), "190 ms of frames: not complete");
    CHECK(!scrl_bus_watch_once(&w), "190 ms of frames: no complete watch yet");
    scrl_bus_watch_frame(&w, base + SCRL_BUS_WATCH_MS);
    CHECK(scrl_bus_watch_ok(&w, base + SCRL_BUS_WATCH_MS), "200 ms of frames: complete");
    CHECK(scrl_bus_watch_once(&w), "200 ms of frames: one complete watch");

    // Silence: not ok after the gap time, with no new frame.
    uint32_t last = base + SCRL_BUS_WATCH_MS;
    CHECK(scrl_bus_watch_ok(&w, last + SCRL_BUS_GAP_MS), "300 ms after the last frame: still ok");
    CHECK(!scrl_bus_watch_ok(&w, last + SCRL_BUS_GAP_MS + 1), "301 ms after the last frame: not ok");

    // A frame after a gap starts a new watch.
    uint32_t back = last + SCRL_BUS_GAP_MS + 1;
    scrl_bus_watch_frame(&w, back);
    CHECK(!scrl_bus_watch_ok(&w, back), "first frame after a gap: a new watch");
    CHECK(scrl_bus_watch_once(&w), "a gap does not take back the one complete watch");
    feed(&w, back + 10, back + SCRL_BUS_WATCH_MS - 10, 10);
    CHECK(!scrl_bus_watch_ok(&w, back + SCRL_BUS_WATCH_MS - 10), "the new watch needs its full time");
    scrl_bus_watch_frame(&w, back + SCRL_BUS_WATCH_MS);
    CHECK(scrl_bus_watch_ok(&w, back + SCRL_BUS_WATCH_MS), "the new watch completes");

    // A frame exactly at the gap limit keeps the watch.
    uint32_t t = back + SCRL_BUS_WATCH_MS + SCRL_BUS_GAP_MS;
    scrl_bus_watch_frame(&w, t);
    CHECK(scrl_bus_watch_ok(&w, t), "a frame 300 ms after the last one keeps the watch");

    // Lost frames: a new watch for the car feature frames and the echoes. The tick keeps its one complete watch.
    scrl_bus_watch_lost(&w);
    CHECK(!scrl_bus_watch_ok(&w, t) && scrl_bus_watch_once(&w), "lost frames: not complete, once stays");
    scrl_bus_watch_frame(&w, t + 1);
    feed(&w, t + 11, t + 1 + SCRL_BUS_WATCH_MS - 10, 10);
    CHECK(!scrl_bus_watch_ok(&w, t + 1 + SCRL_BUS_WATCH_MS - 10), "lost frames: the new watch needs its full time");
    scrl_bus_watch_frame(&w, t + 1 + SCRL_BUS_WATCH_MS);
    CHECK(scrl_bus_watch_ok(&w, t + 1 + SCRL_BUS_WATCH_MS), "lost frames: the new watch completes");
    t += 1 + SCRL_BUS_WATCH_MS;

    // A controller restart: the next frame starts a new watch, whatever its time.
    scrl_bus_watch_restart(&w);
    CHECK(!scrl_bus_watch_ok(&w, t) && !scrl_bus_watch_once(&w), "restart: not complete, and no complete watch");
    scrl_bus_watch_frame(&w, t + 5);
    feed(&w, t + 15, t + 5 + SCRL_BUS_WATCH_MS - 10, 10);
    CHECK(!scrl_bus_watch_ok(&w, t + 5 + SCRL_BUS_WATCH_MS - 10),
          "restart: the watch counts from the first new frame, not from the restart");
    scrl_bus_watch_frame(&w, t + 5 + SCRL_BUS_WATCH_MS);
    CHECK(scrl_bus_watch_ok(&w, t + 5 + SCRL_BUS_WATCH_MS) && scrl_bus_watch_once(&w),
          "restart: complete after its full time");
}

int main(void) {
    printf("test_scrl_bus_watch\n");
    test_watch(1000u);
    test_watch(0u);
    test_watch(0xFFFFFF00u);  // the 32-bit time wraps inside the first watch
    test_watch(0xFFFFFE00u);  // and in the silence after it
    printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
