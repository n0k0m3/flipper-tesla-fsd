#pragma once
/*
 * scrl_bus_watch.h — "does the board know its bus yet?" Header-only and free
 * of ESP-IDF, so the host test covers it (test/test_scrl_bus_watch.cpp).
 *
 * The bus rule of the board needs one fact: did a 0x370 arrive? On a bus that
 * has it, a 0x370 comes every 40 ms (Party CAN) or faster. So the board must
 * receive frames for a while before the absence of 0x370 means anything.
 *
 * The watch is complete after SCRL_BUS_WATCH_MS of frames with no gap above
 * SCRL_BUS_GAP_MS. A gap (car asleep, wires moved), and a restart of the CAN
 * controller, start it again at the next frame. It is also not complete while
 * the last frame is older than SCRL_BUS_GAP_MS: a timer of the car features
 * engine must not send on a bus that went silent.
 *
 * The times are the receive times of the frames, so a slow CAN task does not
 * look like a gap on the bus.
 *
 * Limit: the times are 32-bit milliseconds. A silence of about 49.7 days (and
 * its multiples), to within 300 ms, looks like no silence.
 */

#include <stdbool.h>
#include <stdint.h>

#define SCRL_BUS_WATCH_MS 200u
#define SCRL_BUS_GAP_MS 300u

struct ScrlBusWatch {
    bool running;      // a frame arrived since the last (re)start
    bool complete;
    bool once;         // complete at least one time since the last controller start
    uint32_t start_ms; // receive time of the first frame of this watch
    uint32_t last_ms;  // receive time of the last frame
};

/** The CAN controller restarted: the next frame starts a new watch. */
static inline void scrl_bus_watch_restart(ScrlBusWatch *w) {
    w->running = false;
    w->complete = false;
    w->once = false;
}

/**
 * The board lost received frames. A 0x370 can be among them, so the watch
 * starts again at the next frame. A watch that was complete one time since
 * the controller start stays so for the tick (scrl_bus_watch_once).
 */
static inline void scrl_bus_watch_lost(ScrlBusWatch *w) {
    w->running = false;
    w->complete = false;
}

/** Note one received frame. rx_ms is its receive time. */
static inline void scrl_bus_watch_frame(ScrlBusWatch *w, uint32_t rx_ms) {
    if (!w->running || (uint32_t)(rx_ms - w->last_ms) > SCRL_BUS_GAP_MS) {
        w->running = true;
        w->complete = false;
        w->start_ms = rx_ms;
    } else if ((uint32_t)(rx_ms - w->start_ms) >= SCRL_BUS_WATCH_MS) {
        w->complete = true;
        w->once = true;
    }
    w->last_ms = rx_ms;
}

/**
 * True when a watch completed since the last controller start. The tick uses
 * this weaker rule, so a later gap cannot stop a tick pair in its middle.
 */
static inline bool scrl_bus_watch_once(const ScrlBusWatch *w) {
    return w->once;
}

/** True when the watch is complete and the bus is not silent at now_ms. */
static inline bool scrl_bus_watch_ok(const ScrlBusWatch *w, uint32_t now_ms) {
    return w->running && w->complete && (uint32_t)(now_ms - w->last_ms) <= SCRL_BUS_GAP_MS;
}
