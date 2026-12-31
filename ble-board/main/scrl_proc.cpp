/*
 * scrl_proc.cpp — frame logic. See scrl_proc.h.
 *
 * The order of the steps follows process_frame() in esp32/.firmware/main.cpp:
 * count, bus rule, gate upkeep from the last parsed DAS and speed values, then
 * the parser for this frame's ID, then the Scroll Ack block for 0x3C2.
 */

#include "scrl_proc.h"

#include <atomic>
#include <string.h>

#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

#include "scrl_board.h"
#include "scrl_bus_watch.h"
#include "scrl_can.h"
#include "scrl_logbuf.h"
#include "scrl_scroll_ext.h"
#include "scrl_torque.h"
#include "scroll_ack.h"
#include "../../fsd_logic/fsd_can_ops.h"    // tesla_can_rx_accept
#include "../../fsd_logic/fsd_freshness.h"  // fsd_tx_fresh

// DI_speed. The firmware config.h leaves this ID to fsd_logic/fsd_handler.h,
// which this build does not include (its name collides with the firmware header).
#define SCRL_CAN_ID_DI_SPEED 0x257u
#define SCRL_CAN_ID_LEFT_STALK 0x249u  // SCCM_leftStalk
// The board has one bus. scroll_ack.h calls it can0.
#define SCRL_BUS CAN_BUS_PRIMARY
// The Tesla OTA gate reads 0x318. With traffic for this long and no 0x318, the
// gate cannot close: report it.
#define OTA_BLIND_AFTER_MS 5000u

static SemaphoreHandle_t s_lock;
static FSDState s_state;
static ScrollAckRuntime s_scroll;
static ScrlScrollExt s_scroll_ext;
static ScrlTorque s_torque;
static bool s_torque_ap;  // the last 0x370 reports AP on
static uint32_t s_rx_dropped_seen;  // lost-frame count at the last frame
static bool s_torque_rx_lost;       // frames were lost since the last 0x370
static ScrlSettings s_settings;
static uint32_t s_inhibit;
static std::atomic<bool> s_active;
static std::atomic<uint32_t> s_settings_gen;

static uint32_t s_rx_3c2, s_rx_39b, s_rx_370, s_rx_257, s_rx_318, s_rx_129;
static uint32_t s_first_rx_ms;  // 0 = no frame yet
// Holds every frame of the board until the bus rule can be trusted. The car
// feature frames and the echoes need a complete watch now. The tick needs one
// complete watch since the controller start (scrl_bus_watch_once).
static ScrlBusWatch s_bus_watch;
static_assert(SCRL_SETTINGS_TORQUE_MAX == SCRL_TORQUE_MODE_MAX, "the settings and scrl_torque.h must agree");
// When the last run of model echoes was logged: at most one line each second.
static uint32_t s_torque_run_log_ms;
// A source frame older than the age of the Torque Ack mode gets no echo
// (ScrlTorqueModeDef.age_ms). The TWAI interrupt stamps a frame, and the CAN
// task takes it in about 1 ms. The car sends 0x370 every 10 ms (4 ms at the
// shortest), and the echo has the counter of the next car frame: it must go
// out before that frame.
// A valid 0x39B arrived since the last controller start and since the last
// lost frame. An older DAS state must not open the Torque Ack gate: the frame
// that ended it (an abort) can be among the lost ones. A 0x39B that was in
// the receive queue when the board saw the loss is older too: only a frame
// with a receive time after s_torque_das_after_ms counts.
static bool s_torque_das_current;
static bool s_torque_das_after;        // a loss set s_torque_das_after_ms
static uint32_t s_torque_das_after_ms;

// In an unnamed namespace, with its own name: scrl_proc.cpp and scrl_ota.cpp
// each had a file-scope "struct Lock" with inline members. The linker kept
// one destructor for both, so a proc lock gave the mutex of the other file,
// and the next lock in the same task blocked for ever.
namespace {
struct ProcLock {
    ProcLock() { xSemaphoreTake(s_lock, portMAX_DELAY); }
    ~ProcLock() { xSemaphoreGive(s_lock); }
    ProcLock(const ProcLock &) = delete;
    ProcLock &operator=(const ProcLock &) = delete;
};
}  // namespace

// Effective op mode = the setting, unless something inhibits Active.
static void update_op_mode(void) {
    // A new image on trial is a status flag only: it does not hold the board.
    OpMode mode = (s_settings.op_mode == (uint8_t)OpMode_Active &&
                   (s_inhibit & ~SCRL_INHIBIT_IMAGE_PENDING) == 0u)
                      ? OpMode_Active : OpMode_ListenOnly;
    if (s_state.op_mode != mode) {
        s_state.op_mode = mode;
        // A pair that waits for its second tick must not go on across a mode change.
        scroll_ack_reset_episode(&s_scroll);
        // Torque Ack proves the car frames again in the new mode.
        scrl_torque_restart(&s_torque, scrl_millis());
    }
    s_active.store(mode == OpMode_Active);
}

// The shared nag killer is on only as the model of the hypery modes:
// HYPERY_EPAS (its EPAS-faithful form), HYPERY_STD (its standard form) and
// HYPERY_STD_BURST (the standard form with its burst option).
static void apply_torque_mode(void) {
    const ScrlTorqueModeDef *def = scrl_torque_mode_def(s_settings.torque);
    s_state.nag_killer = def->model;
    s_state.nag_epas_faithful = s_settings.torque == SCRL_TORQUE_MODE_HYPERY_EPAS;
    s_state.nag_burst = def->model_burst;
    scrl_can_set_echo_max_ms(def->wait_ms);
}

void scrl_proc_init(const ScrlSettings &settings, uint32_t inhibit) {
    s_lock = xSemaphoreCreateMutex();
    configASSERT(s_lock);
    // This car has HW4. 0x39B is HW4-only, and the Scroll Ack gate also needs a
    // valid 0x39B before it sends.
    fsd_state_init(&s_state, TeslaHW_HW4);
    // fsd_state_init turns these on for the T-2CAN. The nag killer of the
    // shared code runs here only as the model of the hypery modes of Torque
    // Ack (apply_torque_mode, scrl_torque.h).
    s_state.nag_killer = false;
    s_state.suppress_speed_chime = false;
    memset(&s_scroll, 0, sizeof(s_scroll));
    memset(&s_scroll_ext, 0, sizeof(s_scroll_ext));
    memset(&s_torque, 0, sizeof(s_torque));
    s_torque.last_block = ScrlTorqueBlock::Disabled;
    s_settings = settings;
    scrl_settings_clamp(&s_settings);
    scrl_settings_to_state(s_settings, &s_state);
    apply_torque_mode();
    s_inhibit = inhibit;
    update_op_mode();
}

void scrl_proc_handle_frame(const CanFrame &frame, bool engine_wheel_busy) {
    // Extended and remote frames, and DLC above 8, are counted and not parsed.
    bool usable = tesla_can_rx_accept(frame.id, frame.ext != 0u, frame.req != 0u, frame.dlc);

    ProcLock lock;
    // The time is read under the lock: a wait for the lock must count in the
    // age of the frame.
    uint32_t now = scrl_millis();
    // True when a modified copy of this frame still tracks the car's live frame.
    bool fresh = fsd_tx_fresh(frame.rx_ms, now);
    s_state.rx_count++;
    if (s_first_rx_ms == 0u) s_first_rx_ms = now == 0u ? 1u : now;
    // Lost frames (receive queue full, or an overflow that the backend reports).
    ScrlCanInfo can;
    scrl_can_get_info(&can);
    if (can.rx_dropped != s_rx_dropped_seen) {
        s_rx_dropped_seen = can.rx_dropped;
        s_torque_rx_lost = true;
        s_torque_das_current = false;
        s_torque_das_after = true;
        s_torque_das_after_ms = now;
        scrl_bus_watch_lost(&s_bus_watch);
    }
    scrl_bus_watch_frame(&s_bus_watch, frame.rx_ms != 0u ? frame.rx_ms : now);

    // Bus rule: a bus that carries 0x370 (EPAS) is not Vehicle CAN. After the
    // first 0x370 every frame renews the rule, so a pause of 0x370 does not
    // let a tick out on this bus.
    bool epas = usable && frame.id == CAN_ID_EPAS_STATUS;
    if (epas) {
        if (!s_torque.epas_bus) {
            scrl_log("BUS  0x370 on this bus: Torque Ack only, no tick, no car feature");
            scrl_can_set_torque_bus();
        }
        s_torque.epas_bus = true;
        s_rx_370++;
    }
    if (s_torque.epas_bus) scroll_ack_note_epas(&s_scroll, SCRL_BUS, now);

    // Gate upkeep, from the values of the last parsed DAS and speed frames.
    if (s_state.das_ap_state < DAS_APSTATE_ENGAGED) {
        s_state.ap_unstable_tick_ms = now;
        s_state.soft_engage_latched = false;
        s_state.ap_inject_count = 0;
    }
    fsd_abort_guard_update(&s_state);
    bool autopark_before = s_state.autopark_tx_block;
    fsd_autopark_update(&s_state, now);
    if (!autopark_before && s_state.autopark_tx_block) {
        scrl_log("AUTOPARK in-car Autopark - TX paused");
    } else if (autopark_before && !s_state.autopark_tx_block) {
        scrl_log("AUTOPARK episode ended - TX resumed");
    }

    // Torque Ack: the answer to a hands-on prompt on a bus with 0x370. Every
    // 0x370 goes through it, also one with a wrong DLC: that one must start
    // the proof again.
    if (epas) {
        ScrlTorqueInput in;
        in.mode = s_settings.torque;
        const ScrlTorqueModeDef *def = scrl_torque_mode_def(in.mode);
        // The model of the shared code runs on each 0x370 while its mode is
        // on, as in hypery's firmware: its timers and its torque walk need
        // every frame. It reads the torque of this frame and the last DAS
        // state and steering angle. scrl_torque_step decides if its frame goes out.
        CanFrame model = frame;
        in.model_frame = nullptr;
        if (def->model && frame.dlc == 8u) {
            fsd_handle_epas_status(&s_state, &frame);
            if (fsd_handle_nag_killer(&s_state, &frame, &model, now)) in.model_frame = model.data;
        }
        in.tx_allowed = fsd_can_transmit(&s_state) && scrl_bus_watch_ok(&s_bus_watch, now);
        // A frame with no receive time has no known age: no echo of it.
        in.fresh = frame.rx_ms != 0u && (uint32_t)(now - frame.rx_ms) <= def->age_ms;
        in.echo_pending = scrl_can_echo_pending();
        in.rx_lost = s_torque_rx_lost;
        s_torque_rx_lost = false;
        // The values and the receive time of the same valid 0x39B.
        in.das_fresh = s_torque_das_current && s_scroll.das39b_seen &&
                       (uint32_t)(now - s_scroll.das39b_rx_ms) <= SCROLL_ACK_DAS_FRESH_MS;
        in.das_ap_state = s_scroll.das39b_ap_state;
        in.das_hands_on = s_scroll.das39b_hands_on;
        s_torque_ap = frame.dlc == 8u && (frame.data[6] & 0xE0u) == 0x40u;
        bool proven_before = scrl_torque_proven(&s_torque);
        bool bursting_before = s_torque.bursting;
        CanFrame out = frame;
        if (scrl_torque_step(&s_torque, in, frame.data, frame.dlc, now, out.data)) {
            out.rx_ms = 0;
            // The age again, at the last point before the controller.
            bool sent = (uint32_t)(scrl_millis() - frame.rx_ms) <= def->age_ms &&
                        scrl_can_send_torque(out);
            scrl_torque_complete(&s_torque, sent, now);
            unsigned raw = (unsigned)(((out.data[2] & 0x0Fu) << 8) | out.data[3]);
            if (sent && !bursting_before && !def->model) {
                scrl_log("TORQ 0x370 burst, torque raw %u", raw);
            } else if (sent && !bursting_before && (uint32_t)(now - s_torque_run_log_ms) >= 1000u) {
                // A run of the model ends at each frame that a gate stops, so
                // it can start many times each second.
                s_torque_run_log_ms = now;
                scrl_log("TORQ 0x370 model run, torque raw %u", raw);
            }
        }
        if (proven_before != scrl_torque_proven(&s_torque)) {
            scrl_log(!proven_before ? "TORQ 0x370 checksum and counter fit"
                     : s_torque.last_block == ScrlTorqueBlock::BadFrame
                         ? "TORQ 0x370 check starts again: bad car frame, or frames lost"
                         : "TORQ 0x370 check starts again: an echo was still in the controller");
        }
        return;
    }

    if (!usable || frame.dlc == 0u) return;

    // Tesla OTA gate.
    if (frame.id == CAN_ID_GTW_CAR_STATE) {
        s_rx_318++;
        s_state.seen_gtw_car_state++;
        bool was_ota = s_state.tesla_ota_in_progress;
        fsd_handle_gtw_car_state(&s_state, &frame);
        if (!was_ota && s_state.tesla_ota_in_progress) {
            scrl_log("OTA  started - TX suspended");
        } else if (was_ota && !s_state.tesla_ota_in_progress) {
            scrl_log("OTA  finished - TX resumed");
        }
        return;
    }

    // DAS status: AP state and hands-on state.
    if (frame.id == CAN_ID_DAS_STATUS_HW4) {
        s_rx_39b++;
        fsd_handle_das_status_hw4(&s_state, &frame);
        // Latch the values of this same parse, with the receive time.
        scroll_ack_note_hw4_das(&s_scroll, SCRL_BUS, frame, s_state.das_ap_state,
                                s_state.das_hands_on_state);
        if (s_state.das_hw4_status_seen && frame.dlc == 8u && frame.rx_ms != 0u &&
            (!s_torque_das_after || (int32_t)(frame.rx_ms - s_torque_das_after_ms) > 0)) {
            s_torque_das_current = true;
            s_torque_das_after = false;
        }
        return;
    }

    // Steering angle: feeds the Soft Engage gate (off by default).
    if (frame.id == CAN_ID_STEER_ANGLE) {
        s_rx_129++;
        fsd_handle_steering_angle(&s_state, &frame, now);
        return;
    }

    // Vehicle speed: feeds the Autopark release.
    if (frame.id == SCRL_CAN_ID_DI_SPEED) {
        s_rx_257++;
        fsd_handle_di_speed(&s_state, &frame);
        s_state.last_speed_tick_ms = now;
        return;
    }

    // Left stalk button: it opens the wiper menu. Starts the manual hold.
    if (frame.id == SCRL_CAN_ID_LEFT_STALK) {
        scroll_ack_note_left_stalk(&s_scroll, frame, now);
        return;
    }

    if (frame.id != CAN_ID_VCLEFT_SWITCH) return;
    s_rx_3c2++;

    // Scroll Ack: copy the car's own idle page-1 frame and send a left tick
    // pair. Same block as on the T-2CAN.
    if (!s_state.scroll_ack) {
        scroll_ack_reset_episode(&s_scroll);
        return;
    }
    bool tx = fsd_can_transmit(&s_state) && scrl_bus_watch_once(&s_bus_watch);
    bool ap_ok = fsd_ap_first_allows(&s_state, now) &&
                 fsd_soft_engage_allows(&s_state, now) &&
                 fsd_abort_guard_allows(&s_state);

    ScrollAckInput in;
    in.enabled = true;
    in.tx_allowed = tx && ap_ok;
    in.bus = SCRL_BUS;
    in.fresh_native = fresh;
    // HW4 is fixed at build time. Also require that a valid 0x39B was seen.
    in.hw4 = s_state.hw_version == TeslaHW_HW4 && s_state.das_hw4_status_seen;
    in.mode = s_state.scroll_ack_mode;
    in.delay_mean_ms = s_state.scroll_ack_delay_ms;
    in.gap_mean_ms = s_state.scroll_ack_gap_ms;
    in.interval_mean_ms = s_state.scroll_ack_interval_ms;
    in.rand = esp_random();
    in.busy = engine_wheel_busy;
    // Board tick orders (alternate, random) become DOWN_UP or UP_DOWN here.
    in.pattern = scrl_ext_pattern(&s_scroll_ext, s_settings.pattern, in.rand);

    bool armed_before = s_scroll.timer_armed;
    CanFrame out;
    ScrollAckAction act = scroll_ack_step(&s_scroll, in, frame, now, &out);
    if (s_settings.feat[SCRL_F_RAND] == 0u) {
        scrl_ext_fix_interval(&s_scroll, armed_before, act, in.mode, in.interval_mean_ms, now);
    }
    if (act == ScrollAckAction::None) return;
    scrl_ext_place_tick(&s_scroll_ext, s_settings.feat[SCRL_F_LR], act, frame, &out);

    bool sent = scrl_can_send(out);
    scroll_ack_complete(&s_scroll, act, sent);
    if (sent && act == ScrollAckAction::FirstTick) scrl_ext_first_sent(&s_scroll_ext, out);
    if (sent) {
        uint8_t field = s_scroll_ext.pair_right ? out.data[3] : out.data[2];
        scrl_log("SCRL 0x3C2 %s tick %s (%s) TX %s",
                 s_scroll_ext.pair_right ? "right" : "left",
                 (field & 0x3Fu) == 0x01u ? "+1" : "-1",
                 act == ScrollAckAction::FirstTick ? "first" : "second",
                 can_bus_name(SCRL_BUS));
    }
}

void scrl_proc_note_can_restart(void) {
    ProcLock lock;
    scrl_torque_restart(&s_torque, scrl_millis());
    scrl_bus_watch_restart(&s_bus_watch);
    // The start empties the receive queue, so every later 0x39B is a new one.
    s_torque_das_current = false;
    s_torque_das_after = false;
}

bool scrl_proc_engine_tx_allowed(void) {
    ProcLock lock;
    return fsd_can_transmit(&s_state) && scrl_bus_watch_ok(&s_bus_watch, scrl_millis()) &&
           !s_torque.epas_bus;
}

void scrl_proc_note_engine_tx(const CanFrame &frame) {
    uint32_t now = scrl_millis();
    ProcLock lock;
    scroll_ack_note_sent(&s_scroll, frame, now);
}

bool scrl_proc_tick_on(void) {
    ProcLock lock;
    return s_settings.enabled && s_state.op_mode == OpMode_Active;
}

bool scrl_proc_set_enabled(bool on) {
    ProcLock lock;
    if (s_settings.enabled == on) return false;
    s_settings.enabled = on;
    scrl_settings_to_state(s_settings, &s_state);
    scroll_ack_reset_episode(&s_scroll);
    update_op_mode();
    s_settings_gen.fetch_add(1);
    return true;
}

ScrlSettings scrl_proc_get_settings(void) {
    ProcLock lock;
    return s_settings;
}

void scrl_proc_set_settings(const ScrlSettings &settings, bool release_bus_off_lock) {
    ProcLock lock;
    bool reset = settings.enabled != s_settings.enabled || settings.mode != s_settings.mode;
    bool torque_changed = settings.torque != s_settings.torque;
    if (release_bus_off_lock && settings.op_mode == (uint8_t)OpMode_Active) {
        s_inhibit &= ~SCRL_INHIBIT_BUS_OFF;
    }
    s_settings = settings;
    scrl_settings_to_state(s_settings, &s_state);
    apply_torque_mode();
    // A new Torque Ack mode proves the car frames again, and a burst ends.
    if (torque_changed) scrl_torque_restart(&s_torque, scrl_millis());
    if (reset) scroll_ack_reset_episode(&s_scroll);
    update_op_mode();
    s_settings_gen.fetch_add(1);
}

uint32_t scrl_proc_settings_gen(void) {
    return s_settings_gen.load();
}

void scrl_proc_set_tsl6(const uint8_t tsl6[SCRL_TSL6_LEN]) {
    ProcLock lock;
    memcpy(s_settings.tsl6, tsl6, SCRL_TSL6_LEN);
    s_settings_gen.fetch_add(1);
}

void scrl_proc_set_inhibit(uint32_t bits, bool on) {
    ProcLock lock;
    if (on) {
        s_inhibit |= bits;
    } else {
        s_inhibit &= ~bits;
    }
    update_op_mode();
}

uint32_t scrl_proc_get_inhibit(void) {
    ProcLock lock;
    return s_inhibit;
}

bool scrl_proc_active(void) {
    return s_active.load();
}

void scrl_proc_fill_status(ScrlStatus *out) {
    uint32_t now = scrl_millis();
    ProcLock lock;
    out->scroll = s_scroll;
    // On a bus with 0x370 the sent count is the count of Torque Ack answers
    // (scrl_status.h). Scroll Ack sends nothing there.
    if (s_torque.epas_bus) out->scroll.sent_count = s_torque.answer_count;
    out->op_mode = s_settings.op_mode;
    out->rx_all = s_state.rx_count;
    out->rx_3c2 = s_rx_3c2;
    out->rx_39b = s_rx_39b;
    out->rx_370 = s_rx_370;
    out->rx_257 = s_rx_257;
    out->rx_318 = s_rx_318;
    out->rx_129 = s_rx_129;

    // Same gates as the Scroll Ack block, without the Soft Engage latch write.
    bool tx_allowed = fsd_can_transmit(&s_state) && fsd_ap_first_allows(&s_state, now) &&
                      (!s_state.soft_engage || s_state.soft_engage_latched) &&
                      fsd_abort_guard_allows(&s_state);
    bool ota_blind = s_rx_318 == 0u && s_first_rx_ms != 0u &&
                     (uint32_t)(now - s_first_rx_ms) > OTA_BLIND_AFTER_MS;
    uint32_t flags = 0;
    if (tx_allowed) flags |= SCRL_FLAG_TX_ALLOWED;
    if (s_scroll.timer_armed) flags |= SCRL_FLAG_TIMER_ARMED;
    if (s_state.op_mode == OpMode_Active) flags |= SCRL_FLAG_ACTIVE;
    if (!scroll_ack_is_vehicle_bus(&s_scroll, SCRL_BUS, now)) flags |= SCRL_FLAG_WRONG_BUS;
    if (ota_blind) flags |= SCRL_FLAG_OTA_BLIND;
    if (s_state.scroll_ack) flags |= SCRL_FLAG_ENABLED;
    if (s_inhibit & SCRL_INHIBIT_BUS_OFF) flags |= SCRL_FLAG_BUS_OFF_LOCK;
    if (s_inhibit & SCRL_INHIBIT_BLE_OTA) flags |= SCRL_FLAG_BLE_OTA;
    if (s_state.autopark_tx_block) flags |= SCRL_FLAG_AUTOPARK;
    if (s_state.tesla_ota_in_progress) flags |= SCRL_FLAG_TESLA_OTA;
    if (s_state.das_hw4_status_seen) flags |= SCRL_FLAG_HW4_SEEN;
    if (s_inhibit & SCRL_INHIBIT_IMAGE_PENDING) flags |= SCRL_FLAG_IMAGE_PENDING;
    if (s_inhibit & SCRL_INHIBIT_CAPTURE) flags |= SCRL_FLAG_CAPTURE;
    if (s_torque.epas_bus) flags |= SCRL_FLAG_TORQUE_BUS | SCRL_FLAG_WRONG_BUS;
    if (scrl_torque_proven(&s_torque)) flags |= SCRL_FLAG_TORQUE_PROVEN;
    if (s_torque_ap) flags |= SCRL_FLAG_TORQUE_AP;
    flags |= ((uint32_t)s_torque.last_block & SCRL_TQBLOCK_MASK)
             << SCRL_TQBLOCK_SHIFT;
    out->flags = flags;
}

void scrl_proc_reset_counters(void) {
    ProcLock lock;
    s_scroll.sent_count = 0;
    s_scroll.pairs_aborted = 0;
    s_torque.sent_count = 0;
    s_torque.bad_frames = 0;
    s_state.rx_count = 0;
    s_rx_3c2 = s_rx_39b = s_rx_370 = s_rx_257 = s_rx_318 = s_rx_129 = 0;
}
