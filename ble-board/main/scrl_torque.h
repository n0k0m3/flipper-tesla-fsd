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
 *   - In its own modes (PROMPT_090, PROMPT, EARLY) it sends only while EPAS
 *     reports AP on, a fresh DAS state shows AP active and a hands-on demand,
 *     and the driver does not hold the wheel. An AP abort (DAS AP state 8 or
 *     9) is not "AP active": no frame then. The hypery modes have the rules
 *     of hypery's code in place of these.
 *   - The owner picks one mode (SCRL_TORQUE_MODE_*, the setting "torque").
 *     SCRL_TORQUE_MODE_DEFS holds the times of each mode.
 *     PROMPT_090 answers hands-on states 3 to 5 of the car (0x39B): the
 *     message shows, and the board answers at once. It has the times of
 *     firmware 0.9.0: bursts of 1.5 s, and 10 ms for the age of the car frame
 *     and for an echo that waits. The owner drove with 0.9.0 on 2026-12-31:
 *     the prompts cleared, and the car showed no fault.
 *     PROMPT answers the same states with shorter times: bursts of 1.0 s and
 *     3 ms. The car sends 0x370 every 10 ms (4 ms at the shortest), and an
 *     echo must go out before the next car frame.
 *     EARLY also answers state 2: the car wants hands and sees none, but no
 *     message shows yet. The board answers it after
 *     SCRL_TORQUE_EARLY_DELAY_MS, so that the message does not come (the
 *     rule of hypery's EPAS-faithful mode). One stay in state 2 gets
 *     SCRL_TORQUE_EARLY_BURSTS bursts. Then the board waits for the prompt:
 *     echoes that do not change the hands-on state do not go on.
 *     HYPERY_EPAS, HYPERY_STD and HYPERY_STD_BURST run hypery's nag killer
 *     (the shared code, fsd_handle_nag_killer) as hypery wrote it. The model
 *     decides when to answer and with which torque, by its own rules: the
 *     board adds no AP gate, no DAS gate and no driver band (the owner's
 *     decision, 2026-12-31). HYPERY_EPAS is the EPAS-faithful form: it
 *     answers hands-on state 2 after 2 s and states 3 to 5 after 1 s, while
 *     the DAS AP state is 2 or higher. HYPERY_STD is the standard form: an
 *     echo of each car frame while the hands-on state is not 0 and not 8,
 *     also with AP off, and the hands-on level bits set to 1.
 *     HYPERY_STD_BURST is the standard form with hypery's burst option: 1 s
 *     on, 1.5 s off, by the clock. These modes have no bursts and no rest of
 *     the board. What stays from the board: Active and the TX gates, the
 *     check of the car frames, one attempt for each echo, and the frame
 *     check (the car frame with another torque value, the counter + 1 and
 *     the checksum).
 *   - It sends in bursts. After each burst, whatever ended it, the board
 *     sends nothing for SCRL_TORQUE_REST_MS. Only time ends this rest.
 *   - It sends an echo only when no echo is still in the controller. The
 *     CAN layer gives each echo one attempt and removes it after 3 ms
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
// The modes. 0 and 1 are the values of the switch of firmware 0.9.0 to 0.9.2,
// so an app that knows only the switch still works.
#define SCRL_TORQUE_MODE_OFF 0u
#define SCRL_TORQUE_MODE_PROMPT_090 1u   // answer the prompt, with the times of firmware 0.9.0
#define SCRL_TORQUE_MODE_PROMPT 2u       // answer the prompt, with the short times
#define SCRL_TORQUE_MODE_EARLY 3u        // and the early state after a delay
#define SCRL_TORQUE_MODE_HYPERY_EPAS 4u  // hypery's EPAS-faithful model decides, no bursts
#define SCRL_TORQUE_MODE_HYPERY_STD 5u   // hypery's standard nag killer decides, no bursts
#define SCRL_TORQUE_MODE_HYPERY_STD_BURST 6u  // the same with hypery's burst option
#define SCRL_TORQUE_MODE_MAX 6u
// The torque values that a model frame may have: +/- 1.8 Nm, the cap of the
// shared code (NAG_TORQUE_RAW_MIN, NAG_TORQUE_RAW_MAX).
#define SCRL_TORQUE_MODEL_RAW_MIN 1870u
#define SCRL_TORQUE_MODEL_RAW_MAX 2230u
// Car frames in a row with a good checksum and counter before the first echo.
#define SCRL_TORQUE_PROOF_FRAMES 25u
// One burst lasts at most this long (SCRL_TORQUE_BURST_090_MS in the mode
// PROMPT_090). Then the board sends nothing for the rest.
#define SCRL_TORQUE_BURST_MS 1000u
#define SCRL_TORQUE_BURST_090_MS 1500u
#define SCRL_TORQUE_REST_MS 1500u
// An answer is a group of echoes with no echo in this time before it.
#define SCRL_TORQUE_ANSWER_GAP_MS 1000u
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
// DAS hands-on state 2: hands required, not detected. No message shows yet.
// On the owner's car the prompt came 12 s to 38 s after the start of state 2.
#define SCRL_TORQUE_EARLY_STATE 2u
// The board answers the early state after this time in it.
#define SCRL_TORQUE_EARLY_DELAY_MS 2000u
// Bursts for one stay in the early state. After them the board waits for the prompt.
#define SCRL_TORQUE_EARLY_BURSTS 2u

// Why the last car frame got no echo. The app shows the text.
enum class ScrlTorqueBlock : uint8_t {
    None,          // an echo went out
    Disabled,      // the mode is "off"
    TxDenied,      // Listen-Only, Autopark, Tesla update, bus watch not complete,
                   // an echo still in the controller, the controller refused, or
                   // a model frame that is not a plain echo of the car frame
    BadFrame,      // DLC, checksum or counter of this car frame is wrong, or
                   // the board lost received frames
    NoProof,       // not enough good car frames in a row yet
    Stale,         // the car frame waited too long in the queue
    ApOff,         // EPAS does not report AP on, or DAS does not show AP active
    NoPrompt,      // no fresh DAS state, or the mode has nothing to answer now
    DriverTorque,  // the driver holds the wheel
    Rest,          // the rest between two bursts
};

struct ScrlTorque {
    bool epas_bus;          // a 0x370 arrived in this power cycle
    bool have_counter;
    bool bursting;
    bool resting;
    bool early;             // the car is in the early state, as far as the board knows
    uint8_t early_bursts;   // bursts that began in this stay with no prompt
    uint8_t last_counter;
    uint8_t proof;          // good car frames in a row, stops at the limit
    uint8_t step;           // index of the torque value of the next burst
    ScrlTorqueBlock last_block;
    uint32_t burst_start_ms;
    uint32_t rest_start_ms;
    uint32_t early_start_ms;  // when this stay in the early state began
    uint32_t sent_count;    // echoes that the controller took
    uint32_t answer_count;  // groups of echoes: bursts, or runs of the model
    uint32_t last_sent_ms;  // when the controller took the last echo (sent_count above 0)
    uint32_t bad_frames;    // car frames with a wrong DLC, checksum or counter
    uint32_t model_rejects; // model frames that were not a plain echo of the car frame
};

// What a mode does. One row for each SCRL_TORQUE_MODE_*.
struct ScrlTorqueModeDef {
    bool early;         // it also answers the early state
    bool model;         // the shared model decides when and what, by its own rules: no AP gate,
                        // DAS gate, driver band, burst or rest of the board
    bool level_bits;    // a model frame may have the hands-on level bits (byte 4 bits 7:6) at 1
    bool model_burst;   // the burst option of the shared model is on (scrl_proc.cpp)
    uint16_t burst_ms;  // the longest burst
    uint8_t age_ms;     // the oldest car frame that can become an echo (scrl_proc.cpp)
    uint8_t wait_ms;    // an echo that waits this long in the controller is removed (scrl_can.h)
};
static const ScrlTorqueModeDef SCRL_TORQUE_MODE_DEFS[SCRL_TORQUE_MODE_MAX + 1u] = {
    {false, false, false, false, 0, 3, 3},                           // OFF: sends nothing
    {false, false, false, false, SCRL_TORQUE_BURST_090_MS, 10, 10},  // PROMPT_090
    {false, false, false, false, SCRL_TORQUE_BURST_MS, 3, 3},        // PROMPT
    {true, false, false, false, SCRL_TORQUE_BURST_MS, 3, 3},         // EARLY
    // The hypery modes have the times that worked on the car with 0.9.0.
    {false, true, false, false, 0, 10, 10},                          // HYPERY_EPAS
    {false, true, true, false, 0, 10, 10},                           // HYPERY_STD
    {false, true, true, true, 0, 10, 10},                            // HYPERY_STD_BURST
};
/** The row of a mode. A value above the maximum is "off". */
static inline const ScrlTorqueModeDef *scrl_torque_mode_def(uint8_t mode) {
    return &SCRL_TORQUE_MODE_DEFS[mode <= SCRL_TORQUE_MODE_MAX ? mode : SCRL_TORQUE_MODE_OFF];
}

struct ScrlTorqueInput {
    uint8_t mode;     // SCRL_TORQUE_MODE_*. A value above the maximum is "off"
    bool tx_allowed;  // every TX gate of the board is open
    bool fresh;       // the car frame has a receive time and is new enough to copy
    bool echo_pending;     // an echo is still in the controller
    bool rx_lost;          // the board lost received frames since the last 0x370
    bool das_fresh;        // a valid DAS frame came not long ago
    uint8_t das_ap_state;  // of that frame
    uint8_t das_hands_on;  // of that frame
    // SCRL_TORQUE_MODE_HYPERY_*: the 8 bytes that the shared model made from
    // this car frame, or null when the model made none.
    const uint8_t *model_frame;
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
    t->early = false;
    scrl_torque_end_burst(t, now_ms);
}

/**
 * True when a frame of the shared model is an echo that this board may send:
 * the car frame with a torque value inside the cap, the counter + 1 and the
 * checksum for it. Every other bit is as the car sent it. The hands-on level
 * bits (byte 4 bits 7:6) are as the car sent them, or 1 when level_bits allows
 * it (hypery's standard nag killer sets them to 1).
 */
static inline bool scrl_torque_model_frame_ok(const uint8_t *car, const uint8_t *echo, bool level_bits) {
    uint16_t raw = (uint16_t)(((uint16_t)(echo[2] & 0x0Fu) << 8) | echo[3]);
    bool byte4 = echo[4] == car[4] || (level_bits && echo[4] == (uint8_t)((car[4] & 0x3Fu) | 0x40u));
    return echo[0] == car[0] && echo[1] == car[1] && (echo[2] & 0xF0u) == (car[2] & 0xF0u) &&
           raw >= SCRL_TORQUE_MODEL_RAW_MIN && raw <= SCRL_TORQUE_MODEL_RAW_MAX && byte4 &&
           echo[5] == car[5] && echo[6] == (uint8_t)((car[6] & 0xF0u) | ((car[6] + 1u) & 0x0Fu)) &&
           echo[7] == tesla_additive_checksum(SCRL_TORQUE_CAN_ID, echo, 7);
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
        t->early = false;
        t->bad_frames++;
        scrl_torque_end_burst(t, now_ms);
        t->last_block = ScrlTorqueBlock::BadFrame;
        return false;
    }
    // An echo that is still in the controller can go out after this car frame,
    // with a counter that the car already used. Stop, and prove the bus again.
    if (in.echo_pending) {
        t->proof = 0;
        t->early = false;
        scrl_torque_end_burst(t, now_ms);
        t->last_block = ScrlTorqueBlock::TxDenied;
        return false;
    }
    if (t->proof < SCRL_TORQUE_PROOF_FRAMES) t->proof++;
    // Only time ends the rest. No gate below can shorten it.
    if (t->resting && (uint32_t)(now_ms - t->rest_start_ms) >= SCRL_TORQUE_REST_MS) {
        t->resting = false;
    }

    // The hands-on demand. A prompt opens the gate at once. In the mode EARLY
    // the early state opens it after its delay. A stay in the early state
    // starts when the board first sees the state and ends with it. A DAS state
    // that is old or not "AP active" is no early state, so the delay starts
    // again after it.
    const ScrlTorqueModeDef *def = scrl_torque_mode_def(in.mode);
    bool model = def->model;
    bool das_active = in.das_fresh && in.das_ap_state == SCRL_TORQUE_DAS_AP_ACTIVE;
    bool prompt = das_active && in.das_hands_on >= SCRL_TORQUE_PROMPT_FIRST &&
                  in.das_hands_on <= SCRL_TORQUE_PROMPT_LAST;
    if (!def->early || !das_active || in.das_hands_on != SCRL_TORQUE_EARLY_STATE) {
        t->early = false;
    } else if (!t->early) {
        t->early = true;
        t->early_start_ms = now_ms;
        t->early_bursts = 0;
    }
    // The limit stops the start of a burst, not a burst that runs.
    bool early_open = t->early && (uint32_t)(now_ms - t->early_start_ms) >= SCRL_TORQUE_EARLY_DELAY_MS &&
                      (t->bursting || t->early_bursts < SCRL_TORQUE_EARLY_BURSTS);
    // The model asks with a frame. A frame that is not a plain echo of this
    // car frame is refused, and counted.
    bool model_reject = model && in.model_frame != nullptr &&
                        !scrl_torque_model_frame_ok(data, in.model_frame, def->level_bits);
    if (model_reject) t->model_rejects++;
    bool demand = model ? (in.model_frame != nullptr && !model_reject) : (prompt || early_open);

    ScrlTorqueBlock block = ScrlTorqueBlock::None;
    uint16_t raw = (uint16_t)(((uint16_t)(data[2] & 0x0Fu) << 8) | data[3]);
    if (in.mode == SCRL_TORQUE_MODE_OFF || in.mode > SCRL_TORQUE_MODE_MAX) block = ScrlTorqueBlock::Disabled;
    else if (!in.tx_allowed || model_reject) block = ScrlTorqueBlock::TxDenied;
    else if (!scrl_torque_proven(t)) block = ScrlTorqueBlock::NoProof;
    else if (!in.fresh) block = ScrlTorqueBlock::Stale;
    // The AP gates, the DAS gate and the driver band are for the modes of the
    // board. A model has its own rules for these.
    else if (!model && (data[6] & 0xE0u) != 0x40u) block = ScrlTorqueBlock::ApOff;
    else if (!model && !in.das_fresh) block = ScrlTorqueBlock::NoPrompt;
    else if (!model && in.das_ap_state != SCRL_TORQUE_DAS_AP_ACTIVE) block = ScrlTorqueBlock::ApOff;
    else if (!demand) block = ScrlTorqueBlock::NoPrompt;
    else if (!model && (raw < SCRL_TORQUE_RAW_FREE_MIN || raw > SCRL_TORQUE_RAW_FREE_MAX))
        block = ScrlTorqueBlock::DriverTorque;
    // The model has no bursts, so it has no rest.
    else if (!model && t->resting) block = ScrlTorqueBlock::Rest;

    if (block != ScrlTorqueBlock::None) {
        scrl_torque_end_burst(t, now_ms);
        t->last_block = block;
        return false;
    }

    // With the model, "bursting" marks a run of echoes. It has no time limit.
    if (!t->bursting) {
        t->bursting = true;
        t->burst_start_ms = now_ms;
        if (!model && !prompt) t->early_bursts++;
    } else if (!model && (uint32_t)(now_ms - t->burst_start_ms) >= def->burst_ms) {
        scrl_torque_end_burst(t, now_ms);
        t->last_block = ScrlTorqueBlock::Rest;
        return false;
    }
    if (model) {
        memcpy(out, in.model_frame, 8);
        return true;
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
        if (t->sent_count == 0u || (uint32_t)(now_ms - t->last_sent_ms) >= SCRL_TORQUE_ANSWER_GAP_MS) {
            t->answer_count++;
        }
        t->last_sent_ms = now_ms;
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
