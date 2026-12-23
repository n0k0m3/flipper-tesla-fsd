#pragma once
/*
 * scrl_torque.h — Torque Ack: the answer to a hands-on prompt on a bus that
 * carries 0x370 (EPAS3P_sysStatus), for example Party CAN. Header-only and
 * free of ESP-IDF, so the host test covers it (test/test_scrl_torque.cpp).
 *
 * On such a bus the board does nothing else: no Scroll Ack tick and no TSL6
 * car feature frame (scrl_proc.cpp). The first 0x370 sets this state for the
 * rest of the power cycle.
 *
 * WARNING: a 0x370 echo from the T-2CAN faulted this car on 2026-11-11
 * (traction control and VDC off until the car slept). The cause is not known.
 * The switch is off by default. This code sends less than that build did:
 *   - It sends only after SCRL_TORQUE_PROOF_FRAMES car frames in a row had the
 *     checksum and the counter step that this code computes. One bad frame
 *     starts the proof again. A car with another checksum gets no frame.
 *   - It sends only while EPAS reports AP on, a fresh DAS state shows AP
 *     active and a hands-on prompt, and the driver does not hold the wheel.
 *     An AP abort (DAS AP state 8 or 9) is not "AP active": no frame then.
 *   - It sends in bursts. After each burst, whatever ended it, the board
 *     sends nothing for SCRL_TORQUE_REST_MS. Only time ends this rest.
 *   - It sends an echo only when no echo is still in the controller. The
 *     CAN layer gives each echo one attempt and removes it after 10 ms
 *     (scrl_can.h).
 *   - It changes only the torque value, the counter and the checksum. The
 *     hands-on level bits (byte 4 bits 7:6) stay as the car sent them.
 *
 * The frame: one copy of each car frame during a burst, sent after it.
 *   bytes 2-3  torque, 12 bits: raw = (Nm + 20.5) / 0.01. 2050 = 0 Nm.
 *              One value for each burst, in turn: +1.5, +1.8, -1.5, -1.8 Nm
 *              (the TSL6 table).
 *   byte 6     low nibble: counter + 1. Bits 7:5: 2 = AP on (EAC active).
 *   byte 7     (0x70 + 0x03 + bytes 0..6) & 0xFF
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "../../fsd_logic/fsd_checksum.h"

#define SCRL_TORQUE_CAN_ID 0x370u
// Car frames in a row with a good checksum and counter before the first echo.
#define SCRL_TORQUE_PROOF_FRAMES 25u
// One burst lasts at most this long. Then the board sends nothing for the rest.
#define SCRL_TORQUE_BURST_MS 1500u
#define SCRL_TORQUE_REST_MS 1500u
// Torque value for 0 Nm, and the driver band: outside 1961..2139 (about
// +/- 0.9 Nm) the driver holds the wheel, and the board sends nothing.
#define SCRL_TORQUE_RAW_ZERO 2050u
#define SCRL_TORQUE_RAW_FREE_MIN 1961u
#define SCRL_TORQUE_RAW_FREE_MAX 2139u
// DAS AP state (0x39B byte 0 bits 3:0) that counts as AP active. The same
// value as the Scroll Ack gate (scroll_ack.h). 8 and 9 are an abort.
#define SCRL_TORQUE_DAS_AP_ACTIVE 6u
// DAS hands-on states (0x39B byte 5 bits 5:2) that are a prompt.
#define SCRL_TORQUE_PROMPT_FIRST 3u
#define SCRL_TORQUE_PROMPT_LAST 5u

// Why the last car frame got no echo. The app shows the text.
enum class ScrlTorqueBlock : uint8_t {
    None,          // an echo went out
    Disabled,      // the switch is off
    TxDenied,      // Listen-Only, Autopark, Tesla update, bus watch not complete,
                   // an echo still in the controller, or the controller refused
    BadFrame,      // DLC, checksum or counter of this car frame is wrong, or
                   // the board lost received frames
    NoProof,       // not enough good car frames in a row yet
    Stale,         // the car frame waited too long in the queue
    ApOff,         // EPAS does not report AP on, or DAS does not show AP active
    NoPrompt,      // no fresh DAS state, or no hands-on prompt
    DriverTorque,  // the driver holds the wheel
    Rest,          // the rest between two bursts
};

struct ScrlTorque {
    bool epas_bus;          // a 0x370 arrived in this power cycle
    bool have_counter;
    bool bursting;
    bool resting;
    uint8_t last_counter;
    uint8_t proof;          // good car frames in a row, stops at the limit
    uint8_t step;           // index of the torque value of the next burst
    ScrlTorqueBlock last_block;
    uint32_t burst_start_ms;
    uint32_t rest_start_ms;
    uint32_t sent_count;    // echoes that the controller took
    uint32_t bad_frames;    // car frames with a wrong DLC, checksum or counter
};

struct ScrlTorqueInput {
    bool enabled;     // the Torque Ack switch
    bool tx_allowed;  // every TX gate of the board is open
    bool fresh;       // the car frame has a receive time and is new enough to copy
    bool echo_pending;     // an echo is still in the controller
    bool rx_lost;          // the board lost received frames since the last 0x370
    bool das_fresh;        // a valid DAS frame came not long ago
    uint8_t das_ap_state;  // of that frame
    uint8_t das_hands_on;  // of that frame
};

static const int16_t SCRL_TORQUE_OFFSETS[4] = {150, 180, -150, -180};

static inline bool scrl_torque_proven(const ScrlTorque *t) {
    return t->proof >= SCRL_TORQUE_PROOF_FRAMES;
}

// Every end of a burst starts the rest.
static inline void scrl_torque_end_burst(ScrlTorque *t, uint32_t now_ms) {
    if (!t->bursting) return;
    t->bursting = false;
    t->step = (uint8_t)((t->step + 1u) & 3u);
    t->resting = true;
    t->rest_start_ms = now_ms;
}

/**
 * Forget what the board learned from the car frames: the proof starts again.
 * Call it when the CAN controller stops or the op mode changes. A burst ends
 * and its rest starts. The bus mark stays.
 */
static inline void scrl_torque_restart(ScrlTorque *t, uint32_t now_ms) {
    t->proof = 0;
    t->have_counter = false;
    scrl_torque_end_burst(t, now_ms);
}

/**
 * Handle one received 0x370 frame. Returns true when out[8] holds an echo to
 * send now. Call scrl_torque_complete() with the result of the send.
 */
static inline bool scrl_torque_step(ScrlTorque *t, const ScrlTorqueInput &in,
                                    const uint8_t *data, uint8_t dlc, uint32_t now_ms,
                                    uint8_t *out) {
    t->epas_bus = true;

    // Proof first, on every frame: it must hold also while the switch is off.
    // Lost frames: the counter chain and the DAS state cannot be trusted.
    bool good = !in.rx_lost && dlc == 8u &&
                tesla_additive_checksum(SCRL_TORQUE_CAN_ID, data, 7) == data[7];
    if (good) {
        uint8_t counter = data[6] & 0x0Fu;
        if (t->have_counter && counter != ((t->last_counter + 1u) & 0x0Fu)) good = false;
        t->have_counter = true;
        t->last_counter = counter;
    } else {
        t->have_counter = false;
    }
    if (!good) {
        t->proof = 0;
        t->bad_frames++;
        scrl_torque_end_burst(t, now_ms);
        t->last_block = ScrlTorqueBlock::BadFrame;
        return false;
    }
    // An echo that is still in the controller can go out after this car frame,
    // with a counter that the car already used. Stop, and prove the bus again.
    if (in.echo_pending) {
        t->proof = 0;
        scrl_torque_end_burst(t, now_ms);
        t->last_block = ScrlTorqueBlock::TxDenied;
        return false;
    }
    if (t->proof < SCRL_TORQUE_PROOF_FRAMES) t->proof++;
    // Only time ends the rest. No gate below can shorten it.
    if (t->resting && (uint32_t)(now_ms - t->rest_start_ms) >= SCRL_TORQUE_REST_MS) {
        t->resting = false;
    }

    ScrlTorqueBlock block = ScrlTorqueBlock::None;
    uint16_t raw = (uint16_t)(((uint16_t)(data[2] & 0x0Fu) << 8) | data[3]);
    if (!in.enabled) block = ScrlTorqueBlock::Disabled;
    else if (!in.tx_allowed) block = ScrlTorqueBlock::TxDenied;
    else if (!scrl_torque_proven(t)) block = ScrlTorqueBlock::NoProof;
    else if (!in.fresh) block = ScrlTorqueBlock::Stale;
    else if ((data[6] & 0xE0u) != 0x40u) block = ScrlTorqueBlock::ApOff;
    else if (!in.das_fresh) block = ScrlTorqueBlock::NoPrompt;
    else if (in.das_ap_state != SCRL_TORQUE_DAS_AP_ACTIVE) block = ScrlTorqueBlock::ApOff;
    else if (in.das_hands_on < SCRL_TORQUE_PROMPT_FIRST || in.das_hands_on > SCRL_TORQUE_PROMPT_LAST)
        block = ScrlTorqueBlock::NoPrompt;
    else if (raw < SCRL_TORQUE_RAW_FREE_MIN || raw > SCRL_TORQUE_RAW_FREE_MAX)
        block = ScrlTorqueBlock::DriverTorque;
    else if (t->resting) block = ScrlTorqueBlock::Rest;

    if (block != ScrlTorqueBlock::None) {
        scrl_torque_end_burst(t, now_ms);
        t->last_block = block;
        return false;
    }

    if (!t->bursting) {
        t->bursting = true;
        t->burst_start_ms = now_ms;
    } else if ((uint32_t)(now_ms - t->burst_start_ms) >= SCRL_TORQUE_BURST_MS) {
        scrl_torque_end_burst(t, now_ms);
        t->last_block = ScrlTorqueBlock::Rest;
        return false;
    }

    uint16_t torque = (uint16_t)((int16_t)SCRL_TORQUE_RAW_ZERO + SCRL_TORQUE_OFFSETS[t->step & 3u]);
    memcpy(out, data, 8);
    out[2] = (uint8_t)((data[2] & 0xF0u) | ((torque >> 8) & 0x0Fu));
    out[3] = (uint8_t)(torque & 0xFFu);
    out[6] = (uint8_t)((data[6] & 0xF0u) | ((data[6] + 1u) & 0x0Fu));
    out[7] = tesla_additive_checksum(SCRL_TORQUE_CAN_ID, out, 7);
    return true;
}

/** Tell the result of the send of the last echo. */
static inline void scrl_torque_complete(ScrlTorque *t, bool sent, uint32_t now_ms) {
    if (sent) {
        t->sent_count++;
        t->last_block = ScrlTorqueBlock::None;
    } else {
        // The controller refused the frame (mode change, bus-off, no slot).
        scrl_torque_end_burst(t, now_ms);
        t->last_block = ScrlTorqueBlock::TxDenied;
    }
}

static inline const char *scrl_torque_block_name(ScrlTorqueBlock block) {
    switch (block) {
        case ScrlTorqueBlock::None: return "none";
        case ScrlTorqueBlock::Disabled: return "disabled";
        case ScrlTorqueBlock::TxDenied: return "tx_denied";
        case ScrlTorqueBlock::BadFrame: return "bad_frame";
        case ScrlTorqueBlock::NoProof: return "no_proof";
        case ScrlTorqueBlock::Stale: return "stale";
        case ScrlTorqueBlock::ApOff: return "ap_off";
        case ScrlTorqueBlock::NoPrompt: return "no_prompt";
        case ScrlTorqueBlock::DriverTorque: return "driver_torque";
        case ScrlTorqueBlock::Rest: return "rest";
    }
    return "unknown";
}
