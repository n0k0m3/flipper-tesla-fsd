// Torque Ack in the mode HYPERY_EPAS with the real model of the shared code
// (esp32/.firmware/fsd_handler.cpp, fsd_handle_nag_killer), wired as
// ble-board/main/scrl_proc.cpp wires it. test_scrl_torque.cpp covers the
// rules of the board with made-up model frames. This test shows that the
// frames of the real model pass the frame check of the board, and that the
// gates of the board stop the model where its own gates are wider.
//
// Build + run:  make -C test test_scrl_torque_model && ./test/test_scrl_torque_model
#include <stdio.h>
#include <string.h>

#include "fsd_handler.h"   // esp32/.firmware (first on the include path)
#include "fsd_checksum.h"
#include "scrl_torque.h"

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

static const uint32_t CAR_MS = 10;  // the car sends 0x370 at 100 Hz

struct Rig {
    FSDState s;
    ScrlTorque t;
    uint32_t now;
    uint8_t counter;
    uint16_t torque;  // of the car frames, raw
    uint8_t das_ap;
    uint8_t das_hands_on;
    int asked;        // frames that the model made
    int sent;         // echoes that the board handed over
    uint16_t raw_min, raw_max;  // torque of the echoes
    uint8_t mode;     // SCRL_TORQUE_MODE_HYPERY_*
    int level1;       // echoes with the hands-on level bits at 1
};

static void rig_init(Rig *r, uint8_t mode) {
    memset(r, 0, sizeof(*r));
    fsd_state_init(&r->s, TeslaHW_HW4);
    // scrl_proc.cpp, apply_torque_mode().
    r->mode = mode;
    r->s.nag_killer = true;
    r->s.nag_epas_faithful = mode == SCRL_TORQUE_MODE_HYPERY_EPAS;
    r->s.nag_burst = false;
    r->now = 100000;
    r->torque = 2050;
    r->das_ap = 6;
    r->das_hands_on = 1;
    r->raw_min = 0xFFFF;
}

// One car frame, as scrl_proc_handle_frame() handles a 0x370.
static void rig_frames(Rig *r, int n) {
    for (int i = 0; i < n; i++) {
        r->now += CAR_MS;
        // As fsd_handle_das_status_hw4() leaves the state after a 0x39B.
        r->s.das_seen = true;
        r->s.das_ap_state = r->das_ap;
        r->s.das_hands_on_state = r->das_hands_on;
        CanFrame car;
        memset(&car, 0, sizeof(car));
        car.id = CAN_ID_EPAS_STATUS;
        car.dlc = 8;
        car.data[0] = 0x12;
        car.data[1] = 0x34;
        car.data[2] = (uint8_t)(0x10 | (r->torque >> 8));
        car.data[3] = (uint8_t)r->torque;
        car.data[4] = 0x05;
        car.data[5] = 0x67;
        car.data[6] = (uint8_t)(0x40 | r->counter);
        car.data[7] = tesla_additive_checksum(0x370, car.data, 7);
        r->counter = (uint8_t)((r->counter + 1) & 15);

        ScrlTorqueInput in;
        in.mode = r->mode;
        in.tx_allowed = true;
        in.fresh = true;
        in.echo_pending = false;
        in.rx_lost = false;
        in.das_fresh = true;
        in.das_ap_state = r->das_ap;
        in.das_hands_on = r->das_hands_on;
        in.model_frame = nullptr;
        CanFrame model = car;
        fsd_handle_epas_status(&r->s, &car);
        if (fsd_handle_nag_killer(&r->s, &car, &model, r->now)) {
            in.model_frame = model.data;
            r->asked++;
        }
        uint8_t out[8];
        if (scrl_torque_step(&r->t, in, car.data, 8, r->now, out)) {
            scrl_torque_complete(&r->t, true, r->now);
            r->sent++;
            uint16_t raw = (uint16_t)(((out[2] & 0x0Fu) << 8) | out[3]);
            if (raw < r->raw_min) r->raw_min = raw;
            if (raw > r->raw_max) r->raw_max = raw;
            if ((out[4] >> 6) == 1u) r->level1++;
            if (r->mode == SCRL_TORQUE_MODE_HYPERY_EPAS) {
                CHECK(out[4] == car.data[4], "the echo keeps the hands-on level bits of the car");
            }
        }
    }
}

static void mark(Rig *r) {
    r->asked = 0;
    r->sent = 0;
    r->raw_min = 0xFFFF;
    r->raw_max = 0;
    r->level1 = 0;
}

int main(void) {
    printf("model of the shared code behind the gates of the board\n");
    Rig r;
    rig_init(&r, SCRL_TORQUE_MODE_HYPERY_EPAS);

    // The first frames in state 1: the model holds its last value for 500 ms after each entry into state 1.
    // At the start that value is 0 Nm (raw 2048). After the 500 ms the model asks for nothing.
    rig_frames(&r, 100);
    CHECK(r.asked == 50 && r.raw_min == 2048 && r.raw_max == 2048,
          "start in state 1: %d model frames, torque raw %u..%u", r.asked, (unsigned)r.raw_min, (unsigned)r.raw_max);
    mark(&r);
    rig_frames(&r, 300);
    CHECK(r.asked == 0 && r.sent == 0, "state 1: no model frame (%d) and no echo (%d)", r.asked, r.sent);

    // State 2: the model waits 2 s, then it asks for each frame, and each frame passes the check of the board.
    r.das_hands_on = 2;
    mark(&r);
    rig_frames(&r, 190);
    CHECK(r.asked == 0 && r.sent == 0, "state 2, first 1.9 s: no model frame (%d)", r.asked);
    rig_frames(&r, 810);
    CHECK(r.asked > 700 && r.sent == r.asked, "state 2, 10 s: %d model frames, %d echoes", r.asked, r.sent);
    CHECK(r.t.model_rejects == 0, "state 2: the board refused %u model frames", (unsigned)r.t.model_rejects);
    CHECK(r.raw_min >= SCRL_TORQUE_MODEL_RAW_MIN && r.raw_max <= SCRL_TORQUE_MODEL_RAW_MAX && r.raw_max > 2050 + 49,
          "state 2: torque raw %u..%u", (unsigned)r.raw_min, (unsigned)r.raw_max);

    // Back to state 1: the model holds its last value for 500 ms, then it stops.
    r.das_hands_on = 1;
    rig_frames(&r, 100);
    mark(&r);
    rig_frames(&r, 200);
    CHECK(r.asked == 0 && r.sent == 0, "state 1 again, after 1 s: no model frame (%d)", r.asked);

    // A prompt (state 3): the model waits 1 s, then it asks, up to its cap of 1.8 Nm.
    r.das_hands_on = 3;
    mark(&r);
    rig_frames(&r, 95);
    CHECK(r.asked == 0, "state 3, first 0.95 s: no model frame (%d)", r.asked);
    rig_frames(&r, 405);
    CHECK(r.asked > 300 && r.sent == r.asked && r.t.model_rejects == 0, "state 3, 5 s: %d model frames, %d echoes",
          r.asked, r.sent);
    CHECK(r.raw_max == SCRL_TORQUE_MODEL_RAW_MAX || r.raw_min == SCRL_TORQUE_MODEL_RAW_MIN,
          "state 3: the torque reaches the cap, raw %u..%u", (unsigned)r.raw_min, (unsigned)r.raw_max);

    // The model runs by its own rules: the board adds no AP gate and no driver band. Its AP rule is DAS AP
    // state 2 or higher.
    r.das_ap = 3;
    mark(&r);
    rig_frames(&r, 300);
    CHECK(r.asked > 0 && r.sent == r.asked, "DAS AP state 3: %d model frames, %d echoes", r.asked, r.sent);
    r.das_ap = 1;
    rig_frames(&r, 100);
    mark(&r);
    rig_frames(&r, 300);
    CHECK(r.asked == 0 && r.sent == 0, "DAS AP state 1: the model asks for nothing (%d)", r.asked);
    r.das_ap = 6;
    rig_frames(&r, 300);

    // The driver holds the wheel. The model stops at 2.5 Nm, not at the 0.9 Nm of the board's own modes.
    r.torque = 2200;  // 1.5 Nm
    mark(&r);
    rig_frames(&r, 300);
    CHECK(r.asked > 0 && r.sent == r.asked, "driver torque 1.5 Nm: %d model frames, %d echoes", r.asked, r.sent);
    r.torque = 2310;  // 2.6 Nm
    mark(&r);
    rig_frames(&r, 300);
    CHECK(r.asked == 0 && r.sent == 0, "driver torque 2.6 Nm: the model asks for nothing (%d)", r.asked);

    // hypery's standard nag killer (the mode HYPERY_STD): it asks for an echo of each car frame in the hands-on
    // states 1, 2 and 3, and it sets the hands-on level bits to 1. Each frame passes the check of the board.
    printf("standard nag killer of the shared code behind the gates of the board\n");
    Rig q;
    rig_init(&q, SCRL_TORQUE_MODE_HYPERY_STD);
    rig_frames(&q, SCRL_TORQUE_PROOF_FRAMES);
    static const uint8_t states[3] = {1, 2, 3};
    for (uint8_t state : states) {
        q.das_hands_on = state;
        mark(&q);
        rig_frames(&q, 500);
        CHECK(q.asked == 500 && q.sent == 500 && q.level1 == 500 && q.t.model_rejects == 0,
              "standard, state %u: %d model frames, %d echoes, %d with level bits 1, %u refused", (unsigned)state,
              q.asked, q.sent, q.level1, (unsigned)q.t.model_rejects);
        CHECK(q.raw_min >= 2050 + 100 - 20 && q.raw_max <= SCRL_TORQUE_MODEL_RAW_MAX,
              "standard, state %u: torque raw %u..%u", (unsigned)state, (unsigned)q.raw_min, (unsigned)q.raw_max);
    }
    // Hands-on state 0 (not required): the model asks for nothing.
    q.das_hands_on = 0;
    mark(&q);
    rig_frames(&q, 300);
    CHECK(q.asked == 0 && q.sent == 0, "standard, state 0: no model frame (%d)", q.asked);
    // hypery's code has no AP gate in this mode, and the board adds none: with DAS AP state 2 (AP available, not
    // on) each frame gets its echo.
    q.das_hands_on = 2;
    q.das_ap = 2;
    mark(&q);
    rig_frames(&q, 300);
    CHECK(q.asked == 300 && q.sent == 300, "standard, AP not on: %d model frames, %d echoes", q.asked, q.sent);
    // The driver holds the wheel. The model stops at 2.5 Nm.
    q.das_ap = 6;
    q.torque = 2200;  // 1.5 Nm
    mark(&q);
    rig_frames(&q, 300);
    CHECK(q.asked == 300 && q.sent == 300, "standard, driver torque 1.5 Nm: %d model frames, %d echoes", q.asked,
          q.sent);
    q.torque = 2310;  // 2.6 Nm
    mark(&q);
    rig_frames(&q, 300);
    CHECK(q.asked == 0 && q.sent == 0, "standard, driver torque 2.6 Nm: the model asks for nothing (%d)", q.asked);

    // hypery's burst option (the mode HYPERY_STD_BURST): by the clock, 1000 ms on and 1500 ms off.
    printf("standard nag killer with its burst option\n");
    Rig u;
    rig_init(&u, SCRL_TORQUE_MODE_HYPERY_STD_BURST);
    u.s.nag_burst = true;  // scrl_proc.cpp, apply_torque_mode()
    u.das_hands_on = 2;
    rig_frames(&u, SCRL_TORQUE_PROOF_FRAMES);
    mark(&u);
    rig_frames(&u, 1000);  // 10 s = 4 cycles of 2500 ms
    CHECK(u.asked == 400 && u.sent == 400 && u.level1 == 400 && u.t.model_rejects == 0,
          "standard with bursts, 10 s: %d model frames, %d echoes, %u refused", u.asked, u.sent,
          (unsigned)u.t.model_rejects);

    printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
