/*
 * test_scrl_torque.cpp — host tests for Torque Ack of the BLE board
 * (ble-board/main/scrl_torque.h): the proof, the gates, the bursts, the frame.
 * Build + run: make -C test check
 */

#include <stdio.h>
#include <string.h>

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

// The car sends 0x370 at 100 Hz (measured on the car, 2026-12-31).
static const uint32_t CAR_MS = 10;
static const int BURST_FRAMES = SCRL_TORQUE_BURST_MS / CAR_MS;
static const int REST_FRAMES = SCRL_TORQUE_REST_MS / CAR_MS;
static const int GIVE_UP_FRAMES = 2 * REST_FRAMES;  // the echoes do not come back
static const int EARLY_FRAMES = SCRL_TORQUE_EARLY_DELAY_MS / CAR_MS;

// A car frame: AP on (byte 6 bits 7:5 = 2), torque 0 Nm (raw 2050), hands-on level 0.
struct Car {
    uint8_t counter = 0;
    uint8_t ap_bits = 0x40;
    uint16_t torque = 2050;
    uint32_t now = 1000;
    uint32_t period = CAR_MS;

    void next(uint8_t d[8]) {
        d[0] = 0x12;
        d[1] = 0x34;
        d[2] = (uint8_t)(0x10 | (torque >> 8));
        d[3] = (uint8_t)torque;
        d[4] = 0x05;
        d[5] = 0x67;
        d[6] = (uint8_t)(ap_bits | counter);
        d[7] = tesla_additive_checksum(0x370, d, 7);
        counter = (uint8_t)((counter + 1) & 15);
        now += period;
    }
};

static ScrlTorqueInput open_input(void) {
    ScrlTorqueInput in;
    in.mode = SCRL_TORQUE_MODE_PROMPT;
    in.tx_allowed = true;
    in.fresh = true;
    in.echo_pending = false;
    in.rx_lost = false;
    in.das_fresh = true;
    in.das_ap_state = 6;
    in.das_hands_on = 3;
    in.model_frame = nullptr;
    return in;
}

// Feed n good frames. Returns the number of echoes; every send succeeds.
static int feed(ScrlTorque *t, Car *car, const ScrlTorqueInput &in, int n, uint8_t *last_out = nullptr,
                uint8_t *last_in = nullptr) {
    int echoes = 0;
    for (int i = 0; i < n; i++) {
        uint8_t d[8], out[8];
        car->next(d);
        if (scrl_torque_step(t, in, d, 8, car->now, out)) {
            scrl_torque_complete(t, true, car->now);
            echoes++;
            if (last_out) memcpy(last_out, out, 8);
            if (last_in) memcpy(last_in, d, 8);
        }
    }
    return echoes;
}

static void test_proof(void) {
    printf("proof\n");
    ScrlTorque t = {};
    Car car;
    ScrlTorqueInput in = open_input();
    CHECK(!t.epas_bus, "no 0x370 yet");
    CHECK(feed(&t, &car, in, SCRL_TORQUE_PROOF_FRAMES - 1) == 0, "no echo before the proof is complete");
    CHECK(t.epas_bus, "the first 0x370 marks the bus");
    CHECK(t.last_block == ScrlTorqueBlock::NoProof, "block %u", (unsigned)t.last_block);
    CHECK(feed(&t, &car, in, 1) == 1, "the frame that completes the proof gets an echo");

    // A wrong checksum starts the proof again.
    uint8_t d[8], out[8];
    car.next(d);
    d[7] ^= 1u;
    CHECK(!scrl_torque_step(&t, in, d, 8, car.now, out), "no echo of a bad frame");
    CHECK(t.last_block == ScrlTorqueBlock::BadFrame && t.bad_frames == 1 && !scrl_torque_proven(&t),
          "bad checksum: block %u bad %u", (unsigned)t.last_block, (unsigned)t.bad_frames);
    CHECK(feed(&t, &car, in, SCRL_TORQUE_PROOF_FRAMES - 1) == 0, "the proof starts again");
    // The bad frame ended a burst, so its rest (1500 ms) runs past the new proof (250 ms).
    CHECK(feed(&t, &car, in, REST_FRAMES - (int)SCRL_TORQUE_PROOF_FRAMES) == 0 && scrl_torque_proven(&t) &&
              t.last_block == ScrlTorqueBlock::Rest,
          "the proof completes again in the rest");
    CHECK(feed(&t, &car, in, 5) > 0, "and the echoes come back after the rest");

    // A counter jump (a lost frame) also starts it again.
    car.counter = (uint8_t)((car.counter + 1) & 15);
    car.next(d);
    CHECK(!scrl_torque_step(&t, in, d, 8, car.now, out) && t.last_block == ScrlTorqueBlock::BadFrame,
          "counter jump: block %u", (unsigned)t.last_block);

    // A short frame.
    car.next(d);
    CHECK(!scrl_torque_step(&t, in, d, 7, car.now, out) && t.last_block == ScrlTorqueBlock::BadFrame,
          "DLC 7 is a bad frame");

    // The proof runs also while the switch is off.
    ScrlTorque off = {};
    Car car2;
    ScrlTorqueInput in_off = open_input();
    in_off.mode = SCRL_TORQUE_MODE_OFF;
    CHECK(feed(&off, &car2, in_off, 40) == 0 && scrl_torque_proven(&off) &&
          off.last_block == ScrlTorqueBlock::Disabled, "switch off: proof yes, echo no");
}

static void test_gates(void) {
    printf("gates\n");
    struct Case {
        const char *name;
        ScrlTorqueBlock want;
        void (*change)(ScrlTorqueInput *, Car *);
    };
    static const Case cases[] = {
        {"switch off", ScrlTorqueBlock::Disabled, [](ScrlTorqueInput *in, Car *) { in->mode = SCRL_TORQUE_MODE_OFF; }},
        {"TX denied", ScrlTorqueBlock::TxDenied, [](ScrlTorqueInput *in, Car *) { in->tx_allowed = false; }},
        {"stale", ScrlTorqueBlock::Stale, [](ScrlTorqueInput *in, Car *) { in->fresh = false; }},
        {"AP off", ScrlTorqueBlock::ApOff, [](ScrlTorqueInput *, Car *car) { car->ap_bits = 0x20; }},
        {"EPAS AP bits 3", ScrlTorqueBlock::ApOff, [](ScrlTorqueInput *, Car *car) { car->ap_bits = 0x60; }},
        {"DAS state old", ScrlTorqueBlock::NoPrompt, [](ScrlTorqueInput *in, Car *) { in->das_fresh = false; }},
        {"DAS AP available", ScrlTorqueBlock::ApOff, [](ScrlTorqueInput *in, Car *) { in->das_ap_state = 2; }},
        {"DAS AP state 5", ScrlTorqueBlock::ApOff, [](ScrlTorqueInput *in, Car *) { in->das_ap_state = 5; }},
        {"DAS AP aborting", ScrlTorqueBlock::ApOff, [](ScrlTorqueInput *in, Car *) { in->das_ap_state = 8; }},
        {"DAS AP aborted", ScrlTorqueBlock::ApOff, [](ScrlTorqueInput *in, Car *) { in->das_ap_state = 9; }},
        {"hands-on 0", ScrlTorqueBlock::NoPrompt, [](ScrlTorqueInput *in, Car *) { in->das_hands_on = 0; }},
        {"hands-on 1", ScrlTorqueBlock::NoPrompt, [](ScrlTorqueInput *in, Car *) { in->das_hands_on = 1; }},
        {"hands-on 2 in the mode PROMPT", ScrlTorqueBlock::NoPrompt,
         [](ScrlTorqueInput *in, Car *) { in->das_hands_on = 2; }},
        {"mode above the maximum", ScrlTorqueBlock::Disabled,
         [](ScrlTorqueInput *in, Car *) { in->mode = SCRL_TORQUE_MODE_MAX + 1u; }},
        {"hands-on 6", ScrlTorqueBlock::NoPrompt, [](ScrlTorqueInput *in, Car *) { in->das_hands_on = 6; }},
        {"hands-on 8", ScrlTorqueBlock::NoPrompt, [](ScrlTorqueInput *in, Car *) { in->das_hands_on = 8; }},
        {"driver torque high", ScrlTorqueBlock::DriverTorque, [](ScrlTorqueInput *, Car *car) { car->torque = 2140; }},
        {"driver torque low", ScrlTorqueBlock::DriverTorque, [](ScrlTorqueInput *, Car *car) { car->torque = 1960; }},
    };
    for (const Case &c : cases) {
        ScrlTorque t = {};
        Car car;
        ScrlTorqueInput in = open_input();
        c.change(&in, &car);
        CHECK(feed(&t, &car, in, 60) == 0, "%s: no echo", c.name);
        CHECK(t.last_block == c.want, "%s: block %u", c.name, (unsigned)t.last_block);
        CHECK(t.sent_count == 0, "%s: sent count", c.name);
    }
    // Each prompt level sends.
    for (uint8_t level = 3; level <= 5; level++) {
        ScrlTorque t = {};
        Car car;
        ScrlTorqueInput in = open_input();
        in.das_hands_on = level;
        CHECK(feed(&t, &car, in, 40) > 0, "hands-on %u is a prompt", (unsigned)level);
    }
    // The edges of the driver band send.
    static const uint16_t edges[2] = {1961, 2139};
    for (uint16_t raw : edges) {
        ScrlTorque t = {};
        Car car;
        car.torque = raw;
        CHECK(feed(&t, &car, open_input(), 40) > 0, "raw %u is inside the band", (unsigned)raw);
    }
}

static void test_frame(void) {
    printf("frame\n");
    ScrlTorque t = {};
    Car car;
    uint8_t out[8], in_frame[8];
    feed(&t, &car, open_input(), SCRL_TORQUE_PROOF_FRAMES, out, in_frame);
    unsigned raw = ((out[2] & 0x0Fu) << 8) | out[3];
    CHECK(raw == 2200, "first burst: +1.5 Nm, raw %u", raw);
    CHECK((out[2] & 0xF0u) == (in_frame[2] & 0xF0u), "byte 2 high nibble kept");
    CHECK(out[0] == in_frame[0] && out[1] == in_frame[1] && out[4] == in_frame[4] && out[5] == in_frame[5],
          "bytes 0, 1, 4, 5 kept (hands-on level too)");
    CHECK((out[6] & 0xF0u) == (in_frame[6] & 0xF0u) && (out[6] & 15u) == ((in_frame[6] + 1u) & 15u),
          "counter + 1, AP bits kept: %02x -> %02x", in_frame[6], out[6]);
    CHECK(out[7] == tesla_additive_checksum(0x370, out, 7), "checksum of the echo");

    // Counter wrap 15 -> 0.
    ScrlTorque w = {};
    Car car2;
    car2.counter = 7;  // frame 25 has counter 15
    feed(&w, &car2, open_input(), SCRL_TORQUE_PROOF_FRAMES, out, in_frame);
    CHECK((in_frame[6] & 15u) == 15u && (out[6] & 15u) == 0u && (out[6] & 0xF0u) == 0x40u,
          "counter wraps: %02x -> %02x", in_frame[6], out[6]);
}

static void test_bursts(void) {
    printf("bursts\n");
    ScrlTorqueInput in = open_input();
    // 10 ms a frame: a burst of 1000 ms holds 100 echoes (0..990 ms), and a rest of 1500 ms holds 150 frames.
    // The car frames have jitter (4 ms to 16 ms on the car). 7 ms a frame divides neither time: the burst ends
    // at the first frame at or after 1000 ms (143 echoes, 0..994 ms), and the rest at the first frame at or
    // after 1500 ms (215 frames).
    static const struct {
        uint32_t period;
        int echoes, rest;
    } rates[] = {{CAR_MS, 100, 150}, {7, 143, 215}};
    static const unsigned want_raw[5] = {2200, 2230, 1900, 1870, 2200};
    for (const auto &rate : rates) {
        ScrlTorque t = {};
        Car car;
        car.period = rate.period;
        feed(&t, &car, in, SCRL_TORQUE_PROOF_FRAMES - 1);
        for (int burst = 0; burst < 5; burst++) {
            int echoes = 0, rest = 0;
            unsigned raw = 0;
            for (;;) {
                uint8_t d[8], out[8];
                car.next(d);
                if (scrl_torque_step(&t, in, d, 8, car.now, out)) {
                    scrl_torque_complete(&t, true, car.now);
                    if (rest > 0) {  // first echo of the next burst: undo and stop
                        t.sent_count--;
                        t.bursting = false;
                        car.counter = (uint8_t)((car.counter + 15) & 15);
                        car.now -= car.period;
                        t.last_counter = (uint8_t)((t.last_counter + 15) & 15);
                        break;
                    }
                    echoes++;
                    raw = ((out[2] & 0x0Fu) << 8) | out[3];
                } else {
                    CHECK(t.last_block == ScrlTorqueBlock::Rest, "burst %d: block %u", burst, (unsigned)t.last_block);
                    rest++;
                }
                if (rest > GIVE_UP_FRAMES) break;
            }
            CHECK(echoes == rate.echoes, "%u ms, burst %d: %d echoes", (unsigned)rate.period, burst, echoes);
            CHECK(rest == rate.rest, "%u ms, burst %d: %d frames of rest (1500 ms)", (unsigned)rate.period, burst,
                  rest);
            CHECK(raw == want_raw[burst], "%u ms, burst %d: raw %u", (unsigned)rate.period, burst, raw);
        }
    }

    // The prompt ends in a burst: stop at once, and the rest starts. A prompt
    // that comes back in the rest waits for its end.
    ScrlTorque p = {};
    Car car2;
    CHECK(feed(&p, &car2, in, SCRL_TORQUE_PROOF_FRAMES + 4) == 5, "5 echoes");
    ScrlTorqueInput quiet = in;
    quiet.das_hands_on = 1;
    CHECK(feed(&p, &car2, quiet, 3) == 0 && !p.bursting && p.resting, "prompt gone: no echo, the rest runs");
    // 3 frames of the rest are over (the first one started it at 0 ms): 147 more frames stay silent.
    CHECK(feed(&p, &car2, in, REST_FRAMES - 3) == 0 && p.last_block == ScrlTorqueBlock::Rest,
          "prompt back in the rest: no echo, block %u", (unsigned)p.last_block);
    uint8_t out[8];
    CHECK(feed(&p, &car2, in, 1, out) == 1, "first frame after 1500 ms of rest: echo");
    CHECK((((out[2] & 0x0Fu) << 8) | out[3]) == 2230u, "the next burst uses the next torque value");

    // No gate shortens a rest: a stale frame, the driver's hand, the switch
    // and a bad car frame in the rest all leave its end where it was.
    static const struct {
        const char *name;
        void (*change)(ScrlTorqueInput *, Car *, uint8_t *);
    } breaks[] = {
        {"stale frame", [](ScrlTorqueInput *i, Car *, uint8_t *) { i->fresh = false; }},
        {"driver torque", [](ScrlTorqueInput *, Car *c, uint8_t *) { c->torque = 2300; }},
        {"switch off", [](ScrlTorqueInput *i, Car *, uint8_t *) { i->mode = SCRL_TORQUE_MODE_OFF; }},
        {"TX denied", [](ScrlTorqueInput *i, Car *, uint8_t *) { i->tx_allowed = false; }},
    };
    for (const auto &b : breaks) {
        ScrlTorque s = {};
        Car c;
        feed(&s, &c, in, SCRL_TORQUE_PROOF_FRAMES - 1 + BURST_FRAMES);  // one full burst
        CHECK(s.sent_count == (uint32_t)BURST_FRAMES, "%s: full burst, %u echoes", b.name, (unsigned)s.sent_count);
        CHECK(feed(&s, &c, in, 1) == 0 && s.resting, "%s: the rest starts", b.name);
        uint32_t rest_start = c.now;
        ScrlTorqueInput other = in;
        uint16_t torque = c.torque;
        b.change(&other, &c, nullptr);
        CHECK(feed(&s, &c, other, 2) == 0, "%s: no echo", b.name);
        c.torque = torque;
        int silent = 0;
        while (feed(&s, &c, in, 1) == 0 && silent < GIVE_UP_FRAMES) silent++;
        CHECK(silent < GIVE_UP_FRAMES, "%s: the echoes come back", b.name);
        CHECK((uint32_t)(c.now - rest_start) >= SCRL_TORQUE_REST_MS &&
                  (uint32_t)(c.now - rest_start) < SCRL_TORQUE_REST_MS + 2u * CAR_MS,
              "%s: echo %u ms after the rest start", b.name, (unsigned)(c.now - rest_start));
    }
    {
        ScrlTorque s = {};
        Car c;
        feed(&s, &c, in, SCRL_TORQUE_PROOF_FRAMES - 1 + BURST_FRAMES);
        CHECK(feed(&s, &c, in, 1) == 0 && s.resting, "bad frame: the rest starts");
        uint32_t rest_start = c.now;
        uint8_t d[8], o[8];
        c.next(d);
        d[7] ^= 1u;
        CHECK(!scrl_torque_step(&s, in, d, 8, c.now, o), "bad frame in the rest");
        int silent = 0;
        while (feed(&s, &c, in, 1) == 0 && silent < GIVE_UP_FRAMES) silent++;
        CHECK(silent < GIVE_UP_FRAMES, "bad frame: the echoes come back");
        CHECK((uint32_t)(c.now - rest_start) >= SCRL_TORQUE_REST_MS && silent >= (int)SCRL_TORQUE_PROOF_FRAMES - 1,
              "bad frame: echo %u ms after the rest start, after a new proof (%d silent frames)",
              (unsigned)(c.now - rest_start), silent);
    }

    // An echo that did not leave the controller before the next car frame:
    // stop, rest, and prove the car frames again.
    ScrlTorque e = {};
    Car car4;
    CHECK(feed(&e, &car4, in, SCRL_TORQUE_PROOF_FRAMES + 2) == 3, "3 echoes");
    ScrlTorqueInput late = in;
    late.echo_pending = true;
    CHECK(feed(&e, &car4, late, 1) == 0 && e.last_block == ScrlTorqueBlock::TxDenied && !e.bursting &&
              e.resting && !scrl_torque_proven(&e),
          "pending echo: block %u", (unsigned)e.last_block);
    CHECK(feed(&e, &car4, in, SCRL_TORQUE_PROOF_FRAMES - 1) == 0, "pending echo: a new proof is needed");
    // The proof stays at 0 for as long as the echo is in the controller.
    ScrlTorque e2 = {};
    Car car4b;
    ScrlTorqueInput no_prompt = in;
    no_prompt.das_hands_on = 1;
    feed(&e2, &car4b, no_prompt, 40);  // proven, and no burst: so no rest hides the proof below
    CHECK(scrl_torque_proven(&e2) && !e2.resting, "proven with no burst");
    ScrlTorqueInput stuck = no_prompt;
    stuck.echo_pending = true;
    feed(&e2, &car4b, stuck, 60);
    CHECK(e2.proof == 0, "a pending echo holds the proof at 0, proof %u", (unsigned)e2.proof);
    CHECK(feed(&e2, &car4b, in, SCRL_TORQUE_PROOF_FRAMES - 1) == 0 && e2.last_block == ScrlTorqueBlock::NoProof,
          "after it: 24 good frames give no echo, block %u", (unsigned)e2.last_block);
    CHECK(feed(&e2, &car4b, in, 1) == 1, "after it: frame 25 gets the echo");

    // Lost received frames: the same as a bad car frame.
    ScrlTorque l = {};
    Car car4c;
    feed(&l, &car4c, no_prompt, 40);
    ScrlTorqueInput lost = in;
    lost.rx_lost = true;
    CHECK(feed(&l, &car4c, lost, 1) == 0 && l.last_block == ScrlTorqueBlock::BadFrame && l.proof == 0 &&
              l.bad_frames == 1,
          "lost frames: block %u", (unsigned)l.last_block);
    CHECK(feed(&l, &car4c, in, SCRL_TORQUE_PROOF_FRAMES - 1) == 0 && l.last_block == ScrlTorqueBlock::NoProof,
          "lost frames: 24 good frames give no echo");
    CHECK(feed(&l, &car4c, in, 1) == 1, "lost frames: frame 25 gets the echo");

    // A controller stop or a mode change: the proof starts again, a burst ends.
    ScrlTorque m = {};
    Car car5;
    CHECK(feed(&m, &car5, in, SCRL_TORQUE_PROOF_FRAMES + 2) == 3, "3 echoes");
    scrl_torque_restart(&m, car5.now);
    CHECK(m.epas_bus && !scrl_torque_proven(&m) && !m.bursting && m.resting, "restart keeps only the bus mark");
    CHECK(feed(&m, &car5, in, SCRL_TORQUE_PROOF_FRAMES - 1) == 0, "restart: no echo before a new proof");
    int after = 0;
    while (feed(&m, &car5, in, 1) == 0 && after < GIVE_UP_FRAMES) after++;
    CHECK(after < GIVE_UP_FRAMES, "restart: echoes come back after the proof and the rest");
    // The same with no burst before the restart, so no rest hides the proof.
    ScrlTorque m2 = {};
    Car car5b;
    feed(&m2, &car5b, no_prompt, 40);
    scrl_torque_restart(&m2, car5b.now);
    CHECK(!m2.resting && m2.proof == 0, "restart with no burst: no rest, proof 0");
    CHECK(feed(&m2, &car5b, in, SCRL_TORQUE_PROOF_FRAMES - 1) == 0 && m2.last_block == ScrlTorqueBlock::NoProof,
          "restart: 24 good frames give no echo, block %u", (unsigned)m2.last_block);
    CHECK(feed(&m2, &car5b, in, 1) == 1, "restart: frame 25 gets the echo");
    // A counter that does not follow the last one before the restart is fine.
    ScrlTorque j = {};
    Car car6;
    feed(&j, &car6, in, SCRL_TORQUE_PROOF_FRAMES);
    scrl_torque_restart(&j, car6.now);
    car6.counter = (uint8_t)((car6.counter + 5) & 15);
    feed(&j, &car6, in, 1);
    CHECK(j.bad_frames == 0 && j.proof == 1, "restart: the first frame after it starts a new counter chain");

    // A refused send ends the burst and starts a rest.
    ScrlTorque r = {};
    Car car3;
    feed(&r, &car3, in, SCRL_TORQUE_PROOF_FRAMES - 1);
    uint8_t d[8];
    car3.next(d);
    CHECK(scrl_torque_step(&r, in, d, 8, car3.now, out), "an echo is due");
    scrl_torque_complete(&r, false, car3.now);
    CHECK(r.sent_count == 0 && r.resting && r.last_block == ScrlTorqueBlock::TxDenied, "refused send");
    uint32_t refused_at = car3.now;
    int waited = 0;
    while (feed(&r, &car3, in, 1) == 0 && waited < GIVE_UP_FRAMES) waited++;
    CHECK(waited < GIVE_UP_FRAMES && (uint32_t)(car3.now - refused_at) >= SCRL_TORQUE_REST_MS &&
              (uint32_t)(car3.now - refused_at) < SCRL_TORQUE_REST_MS + 2u * CAR_MS,
          "refused send: the next echo comes %u ms later", (unsigned)(car3.now - refused_at));
}

// The early answer: hands-on state 2 (hands required, not detected) opens the
// gate after SCRL_TORQUE_EARLY_DELAY_MS, before the car shows its message.
static void test_early(void) {
    printf("early answer\n");
    ScrlTorqueInput prompt = open_input();
    prompt.mode = SCRL_TORQUE_MODE_EARLY;
    ScrlTorqueInput early = prompt;
    early.das_hands_on = SCRL_TORQUE_EARLY_STATE;
    ScrlTorqueInput seen = prompt;
    seen.das_hands_on = 1;  // the car detects hands

    // The mode PROMPT does not answer the early state.
    {
        ScrlTorque t = {};
        Car car;
        ScrlTorqueInput in = open_input();
        in.das_hands_on = SCRL_TORQUE_EARLY_STATE;
        CHECK(feed(&t, &car, in, 10000 / CAR_MS) == 0 && t.last_block == ScrlTorqueBlock::NoPrompt && !t.early,
              "mode PROMPT: no echo in 10 s of state 2, block %u", (unsigned)t.last_block);
    }

    // The first frame starts the stay at 0 ms. The frames at 0..1990 ms get no echo.
    {
        ScrlTorque t = {};
        Car car;
        CHECK(feed(&t, &car, early, EARLY_FRAMES) == 0 && t.last_block == ScrlTorqueBlock::NoPrompt,
              "early state: no echo in the delay, block %u", (unsigned)t.last_block);
        uint8_t out[8];
        CHECK(feed(&t, &car, early, 1, out) == 1, "early state: the frame at 2000 ms gets an echo");
        CHECK((((out[2] & 0x0Fu) << 8) | out[3]) == 2200u, "the early answer uses the torque table");
        // The car reports hands: the burst stops at once, and the rest runs.
        CHECK(feed(&t, &car, early, 4) == 4, "the burst runs in the early state");
        CHECK(feed(&t, &car, seen, 3) == 0 && !t.bursting && t.resting, "hands detected: no echo, the rest runs");
        CHECK(t.sent_count == 5, "5 echoes, got %u", (unsigned)t.sent_count);
    }

    // The state goes away for one frame: the delay starts again.
    {
        ScrlTorque t = {};
        Car car;
        CHECK(feed(&t, &car, early, EARLY_FRAMES - 1) == 0, "one frame before the end of the delay: no echo");
        CHECK(feed(&t, &car, seen, 1) == 0, "state 1: no echo");
        CHECK(feed(&t, &car, early, EARLY_FRAMES) == 0, "state 2 again: the delay starts again");
        CHECK(feed(&t, &car, early, 1) == 1, "the echo comes after the new delay");
    }

    // A prompt in the delay: the echo comes at once.
    {
        ScrlTorque t = {};
        Car car;
        CHECK(feed(&t, &car, early, EARLY_FRAMES / 2) == 0, "half of the delay: no echo");
        CHECK(feed(&t, &car, prompt, 1) == 1, "the prompt gets its echo at once");
    }

    // The echoes change nothing in the car: 2 bursts for this stay, then silence. A prompt still gets its answer.
    {
        ScrlTorque t = {};
        Car car;
        feed(&t, &car, early, EARLY_FRAMES);
        CHECK(feed(&t, &car, early, BURST_FRAMES) == BURST_FRAMES, "burst 1 of the stay");
        CHECK(feed(&t, &car, early, REST_FRAMES) == 0 && t.last_block == ScrlTorqueBlock::Rest,
              "the rest after burst 1, block %u", (unsigned)t.last_block);
        CHECK(feed(&t, &car, early, BURST_FRAMES) == BURST_FRAMES, "burst 2 of the stay");
        CHECK(feed(&t, &car, early, 10000 / CAR_MS) == 0 && t.last_block == ScrlTorqueBlock::NoPrompt,
              "no burst 3 in 10 s of the same stay, block %u", (unsigned)t.last_block);
        CHECK(t.sent_count == 2u * BURST_FRAMES, "2 bursts, %u echoes", (unsigned)t.sent_count);
        CHECK(feed(&t, &car, prompt, 1) == 1, "the prompt after the limit gets its echo");
        // The prompt burst ends with the prompt, and its rest holds also in the early state.
        CHECK(feed(&t, &car, seen, 1) == 0 && t.resting, "hands detected: the rest runs");
        // A new stay has its own delay and its own bursts.
        CHECK(feed(&t, &car, early, EARLY_FRAMES) == 0, "a new stay: the delay runs again");
        CHECK(feed(&t, &car, early, BURST_FRAMES) == BURST_FRAMES, "a new stay: the bursts come back");
    }

    // The rest is longer than what is left of the delay: the rest decides.
    {
        ScrlTorque t = {};
        Car car;
        feed(&t, &car, prompt, SCRL_TORQUE_PROOF_FRAMES - 1);
        CHECK(feed(&t, &car, prompt, 5) == 5, "a prompt burst");
        // The first early frame ends the burst and starts the rest and the stay at the same time.
        int silent = 0;
        while (feed(&t, &car, early, 1) == 0 && silent < GIVE_UP_FRAMES + EARLY_FRAMES) silent++;
        CHECK(silent == EARLY_FRAMES, "rest 1500 ms, delay 2000 ms: %d silent frames", silent);
    }

    // A DAS state that is old, or not "AP active", is no early state: no echo, and the delay starts again.
    static const struct {
        const char *name;
        void (*change)(ScrlTorqueInput *);
    } gaps[] = {
        {"DAS state old", [](ScrlTorqueInput *in) { in->das_fresh = false; }},
        {"DAS AP available", [](ScrlTorqueInput *in) { in->das_ap_state = 2; }},
        {"DAS AP aborting", [](ScrlTorqueInput *in) { in->das_ap_state = 8; }},
    };
    for (const auto &g : gaps) {
        ScrlTorque t = {};
        Car car;
        ScrlTorqueInput gap = early;
        g.change(&gap);
        CHECK(feed(&t, &car, gap, 2 * EARLY_FRAMES) == 0, "%s: no echo in state 2", g.name);
        CHECK(feed(&t, &car, early, EARLY_FRAMES) == 0, "%s: the delay starts when the state is good", g.name);
        CHECK(feed(&t, &car, early, 1) == 1, "%s: then the echo comes", g.name);
        ScrlTorque u = {};
        Car car2;
        feed(&u, &car2, early, EARLY_FRAMES - 1);
        CHECK(feed(&u, &car2, gap, 1) == 0 && feed(&u, &car2, early, EARLY_FRAMES) == 0 &&
                  feed(&u, &car2, early, 1) == 1,
              "%s for one frame in the delay: the delay starts again", g.name);
    }

    // A bad car frame and a restart in the delay start the delay again.
    {
        ScrlTorque t = {};
        Car car;
        feed(&t, &car, early, EARLY_FRAMES - 1);
        uint8_t d[8], out[8];
        car.next(d);
        d[7] ^= 1u;
        CHECK(!scrl_torque_step(&t, early, d, 8, car.now, out), "no echo of a bad frame");
        CHECK(feed(&t, &car, early, EARLY_FRAMES) == 0, "bad frame: the delay starts again");
        CHECK(feed(&t, &car, early, 1) == 1, "bad frame: the echo comes after the new delay");

        ScrlTorque r = {};
        Car car2;
        feed(&r, &car2, early, EARLY_FRAMES - 1);
        scrl_torque_restart(&r, car2.now);
        CHECK(feed(&r, &car2, early, EARLY_FRAMES) == 0, "restart: the delay starts again");
        CHECK(feed(&r, &car2, early, 1) == 1, "restart: the echo comes after the new delay");
    }

    // An echo that is still in the controller starts the delay again, as it starts the proof again.
    {
        ScrlTorque t = {};
        Car car;
        feed(&t, &car, early, EARLY_FRAMES - 1);
        ScrlTorqueInput pending = early;
        pending.echo_pending = true;
        CHECK(feed(&t, &car, pending, 1) == 0, "echo pending: no echo");
        CHECK(feed(&t, &car, early, EARLY_FRAMES) == 0, "echo pending: the delay starts again");
        CHECK(feed(&t, &car, early, 1) == 1, "echo pending: the echo comes after the new delay");
    }

    // The switch, the driver's hand and AP per EPAS close the gate also in the early state.
    static const struct {
        const char *name;
        ScrlTorqueBlock want;
        void (*change)(ScrlTorqueInput *, Car *);
    } closed[] = {
        {"mode off", ScrlTorqueBlock::Disabled, [](ScrlTorqueInput *in, Car *) { in->mode = SCRL_TORQUE_MODE_OFF; }},
        {"TX denied", ScrlTorqueBlock::TxDenied, [](ScrlTorqueInput *in, Car *) { in->tx_allowed = false; }},
        {"stale", ScrlTorqueBlock::Stale, [](ScrlTorqueInput *in, Car *) { in->fresh = false; }},
        {"EPAS AP off", ScrlTorqueBlock::ApOff, [](ScrlTorqueInput *, Car *car) { car->ap_bits = 0x20; }},
        {"driver torque", ScrlTorqueBlock::DriverTorque, [](ScrlTorqueInput *, Car *car) { car->torque = 2140; }},
    };
    for (const auto &c : closed) {
        ScrlTorque t = {};
        Car car;
        ScrlTorqueInput in = early;
        c.change(&in, &car);
        CHECK(feed(&t, &car, in, 2 * EARLY_FRAMES) == 0 && t.last_block == c.want && t.sent_count == 0,
              "early state, %s: no echo, block %u", c.name, (unsigned)t.last_block);
    }
}

// The model frame for a car frame, as the shared code makes it: another torque
// value, the counter + 1 and the checksum.
static void model_echo(const uint8_t car[8], uint16_t raw, uint8_t out[8]) {
    memcpy(out, car, 8);
    out[2] = (uint8_t)((car[2] & 0xF0u) | (raw >> 8));
    out[3] = (uint8_t)raw;
    out[6] = (uint8_t)((car[6] & 0xF0u) | ((car[6] + 1u) & 0x0Fu));
    out[7] = tesla_additive_checksum(0x370, out, 7);
}

// Feed n good frames in the mode HYPERY_EPAS. The model asks for each frame
// (or for none, with wants = false). spoil may change the model frame.
// Returns the number of echoes; every send succeeds.
static int feed_model(ScrlTorque *t, Car *car, ScrlTorqueInput in, int n, bool wants = true,
                      void (*spoil)(uint8_t *) = nullptr, uint8_t *last_out = nullptr,
                      uint8_t mode = SCRL_TORQUE_MODE_HYPERY_EPAS) {
    int echoes = 0;
    in.mode = mode;
    for (int i = 0; i < n; i++) {
        uint8_t d[8], m[8], out[8];
        car->next(d);
        model_echo(d, 2100, m);
        if (spoil) spoil(m);
        in.model_frame = wants ? m : nullptr;
        if (scrl_torque_step(t, in, d, 8, car->now, out)) {
            scrl_torque_complete(t, true, car->now);
            echoes++;
            CHECK(memcmp(out, m, 8) == 0, "the echo is the model frame");
            if (last_out) memcpy(last_out, out, 8);
        }
    }
    return echoes;
}

// The mode HYPERY_EPAS: the shared model decides when and what. The gates of
// the board stay in front of it, and it has no bursts and no rest.
static void test_model(void) {
    printf("model mode\n");
    const ScrlTorqueInput in = open_input();

    // The model asks for each frame: one echo for each frame after the proof, with no burst limit.
    {
        ScrlTorque t = {};
        Car car;
        CHECK(feed_model(&t, &car, in, SCRL_TORQUE_PROOF_FRAMES - 1) == 0 && t.last_block == ScrlTorqueBlock::NoProof,
              "model: no echo before the proof");
        int n = 3 * BURST_FRAMES + REST_FRAMES;
        CHECK(feed_model(&t, &car, in, n) == n, "model: an echo for each frame, no burst limit and no rest");
        // The model stops asking: no echo. It asks again: the echo comes at once.
        CHECK(feed_model(&t, &car, in, 5, false) == 0 && t.last_block == ScrlTorqueBlock::NoPrompt && !t.bursting,
              "model asks for nothing: no echo, block %u", (unsigned)t.last_block);
        CHECK(feed_model(&t, &car, in, 1) == 1, "model asks again: the echo comes at once, with no rest");
    }

    // The hands-on state itself does not open the gate in this mode: the model decides.
    {
        ScrlTorque t = {};
        Car car;
        CHECK(feed_model(&t, &car, in, 300, false) == 0, "model: a prompt with no model frame gets no echo");
        ScrlTorqueInput idle = in;
        idle.das_hands_on = 1;
        feed_model(&t, &car, idle, 1, false);
        CHECK(feed_model(&t, &car, idle, 3) == 3, "model: its frame goes out in hands-on state 1 too");
    }

    // Active, the TX gates and the age of the car frame stay in front of the model.
    static const struct {
        const char *name;
        ScrlTorqueBlock want;
        void (*change)(ScrlTorqueInput *, Car *);
    } closed[] = {
        {"TX denied", ScrlTorqueBlock::TxDenied, [](ScrlTorqueInput *i, Car *) { i->tx_allowed = false; }},
        {"stale", ScrlTorqueBlock::Stale, [](ScrlTorqueInput *i, Car *) { i->fresh = false; }},
    };
    for (const auto &c : closed) {
        ScrlTorque t = {};
        Car car;
        ScrlTorqueInput i = in;
        c.change(&i, &car);
        CHECK(feed_model(&t, &car, i, 100) == 0 && t.last_block == c.want && t.sent_count == 0,
              "model, %s: no echo, block %u", c.name, (unsigned)t.last_block);
    }
    // The AP gates, the DAS gate and the driver band of the board are not in front of a model: the model has
    // its own rules for these, and its frame goes out.
    static const struct {
        const char *name;
        void (*change)(ScrlTorqueInput *, Car *);
    } open[] = {
        {"EPAS AP off", [](ScrlTorqueInput *, Car *car) { car->ap_bits = 0x20; }},
        {"DAS state old", [](ScrlTorqueInput *i, Car *) { i->das_fresh = false; }},
        {"DAS AP available", [](ScrlTorqueInput *i, Car *) { i->das_ap_state = 2; }},
        {"DAS AP aborting", [](ScrlTorqueInput *i, Car *) { i->das_ap_state = 8; }},
        {"driver torque high", [](ScrlTorqueInput *, Car *car) { car->torque = 2140; }},
        {"driver torque low", [](ScrlTorqueInput *, Car *car) { car->torque = 1960; }},
    };
    for (const auto &c : open) {
        ScrlTorque t = {};
        Car car;
        ScrlTorqueInput i = in;
        c.change(&i, &car);
        int want = 100 - ((int)SCRL_TORQUE_PROOF_FRAMES - 1);
        CHECK(feed_model(&t, &car, i, 100) == want, "model, %s: the frame of the model goes out", c.name);
    }

    // A model frame that is not a plain echo of the car frame does not go out.
    static const struct {
        const char *name;
        void (*spoil)(uint8_t *);
    } spoiled[] = {
        {"byte 0", [](uint8_t *m) { m[0] ^= 1u; m[7] = tesla_additive_checksum(0x370, m, 7); }},
        {"byte 1", [](uint8_t *m) { m[1] ^= 1u; m[7] = tesla_additive_checksum(0x370, m, 7); }},
        {"byte 2 high bits", [](uint8_t *m) { m[2] ^= 0x10u; m[7] = tesla_additive_checksum(0x370, m, 7); }},
        {"hands-on level bits", [](uint8_t *m) { m[4] |= 0x40u; m[7] = tesla_additive_checksum(0x370, m, 7); }},
        {"byte 5", [](uint8_t *m) { m[5] ^= 1u; m[7] = tesla_additive_checksum(0x370, m, 7); }},
        {"AP bits", [](uint8_t *m) { m[6] ^= 0x20u; m[7] = tesla_additive_checksum(0x370, m, 7); }},
        {"counter + 2", [](uint8_t *m) {
             m[6] = (uint8_t)((m[6] & 0xF0u) | ((m[6] + 1u) & 0x0Fu));
             m[7] = tesla_additive_checksum(0x370, m, 7);
         }},
        {"checksum", [](uint8_t *m) { m[7] ^= 1u; }},
        {"torque above the cap", [](uint8_t *m) {
             m[2] = (uint8_t)((m[2] & 0xF0u) | (2231u >> 8));
             m[3] = (uint8_t)2231u;
             m[7] = tesla_additive_checksum(0x370, m, 7);
         }},
        {"torque below the cap", [](uint8_t *m) {
             m[2] = (uint8_t)((m[2] & 0xF0u) | (1869u >> 8));
             m[3] = (uint8_t)1869u;
             m[7] = tesla_additive_checksum(0x370, m, 7);
         }},
    };
    for (const auto &c : spoiled) {
        ScrlTorque t = {};
        Car car;
        CHECK(feed_model(&t, &car, in, 100, true, c.spoil) == 0 && t.last_block == ScrlTorqueBlock::TxDenied,
              "model frame with a wrong %s: no echo, block %u", c.name, (unsigned)t.last_block);
        CHECK(t.model_rejects == 100u, "model frame with a wrong %s: counted, %u", c.name,
              (unsigned)t.model_rejects);
    }
    // The edges of the torque cap go out.
    static const uint16_t caps[2] = {SCRL_TORQUE_MODEL_RAW_MIN, SCRL_TORQUE_MODEL_RAW_MAX};
    for (uint16_t raw : caps) {
        ScrlTorque t = {};
        Car car;
        feed_model(&t, &car, in, SCRL_TORQUE_PROOF_FRAMES - 1);
        uint8_t d[8], m[8], out[8];
        car.next(d);
        model_echo(d, raw, m);
        ScrlTorqueInput i = in;
        i.mode = SCRL_TORQUE_MODE_HYPERY_EPAS;
        i.model_frame = m;
        CHECK(scrl_torque_step(&t, i, d, 8, car.now, out) && memcmp(out, m, 8) == 0, "model torque raw %u goes out",
              (unsigned)raw);
    }

    // The modes PROMPT and EARLY do not use a model frame: the board makes its own echo.
    {
        ScrlTorque t = {};
        Car car;
        feed(&t, &car, in, SCRL_TORQUE_PROOF_FRAMES - 1);
        uint8_t d[8], m[8], out[8];
        car.next(d);
        model_echo(d, 2100, m);
        ScrlTorqueInput i = in;
        i.model_frame = m;
        CHECK(scrl_torque_step(&t, i, d, 8, car.now, out) && (((out[2] & 0x0Fu) << 8) | out[3]) == 2200u,
              "mode PROMPT with a model frame: the echo has the torque of the table");
    }

    // A bad car frame and an echo still in the controller start the proof again, as in the other modes.
    {
        ScrlTorque t = {};
        Car car;
        feed_model(&t, &car, in, SCRL_TORQUE_PROOF_FRAMES + 5);
        ScrlTorqueInput pending = in;
        pending.echo_pending = true;
        CHECK(feed_model(&t, &car, pending, 1) == 0 && !scrl_torque_proven(&t),
              "model, echo pending: the proof starts again");
        CHECK(feed_model(&t, &car, in, SCRL_TORQUE_PROOF_FRAMES - 1) == 0 && feed_model(&t, &car, in, 1) == 1,
              "model: the echoes come back after the proof");
    }
}

// The table of the modes, the mode with the times of firmware 0.9.0, and the count of answers.
static void test_modes(void) {
    printf("modes\n");
    const ScrlTorqueModeDef *d090 = scrl_torque_mode_def(SCRL_TORQUE_MODE_PROMPT_090);
    CHECK(!d090->early && !d090->model && d090->burst_ms == 1500 && d090->age_ms == 10 && d090->wait_ms == 10,
          "PROMPT_090 has the times of firmware 0.9.0");
    for (uint8_t mode = SCRL_TORQUE_MODE_PROMPT; mode <= SCRL_TORQUE_MODE_MAX; mode++) {
        const ScrlTorqueModeDef *d = scrl_torque_mode_def(mode);
        bool model = mode >= SCRL_TORQUE_MODE_HYPERY_EPAS;
        // The modes of the board with the short times have 3 ms. The hypery modes have the 10 ms of 0.9.0.
        uint8_t ms = model ? 10 : 3;
        CHECK(d->age_ms == ms && d->wait_ms == ms, "mode %u: %u ms for the age and for the wait", (unsigned)mode,
              (unsigned)ms);
        CHECK(d->early == (mode == SCRL_TORQUE_MODE_EARLY) && d->model == model &&
                  d->level_bits == (mode >= SCRL_TORQUE_MODE_HYPERY_STD) &&
                  d->model_burst == (mode == SCRL_TORQUE_MODE_HYPERY_STD_BURST),
              "mode %u: early %d, model %d, level bits %d, model burst %d", (unsigned)mode, d->early, d->model,
              d->level_bits, d->model_burst);
    }
    CHECK(!d090->level_bits, "PROMPT_090 has no model");

    // HYPERY_STD: a model frame may have the hands-on level bits at 1, and no other value. The other rules of
    // the model mode hold: no burst limit, and the gates of the board.
    {
        auto level1 = [](uint8_t *m) {
            m[4] = (uint8_t)((m[4] & 0x3Fu) | 0x40u);
            m[7] = tesla_additive_checksum(0x370, m, 7);
        };
        auto level2 = [](uint8_t *m) {
            m[4] = (uint8_t)((m[4] & 0x3Fu) | 0x80u);
            m[7] = tesla_additive_checksum(0x370, m, 7);
        };
        const ScrlTorqueInput in = open_input();
        ScrlTorque t = {};
        Car car;
        feed_model(&t, &car, in, SCRL_TORQUE_PROOF_FRAMES - 1, true, level1, nullptr, SCRL_TORQUE_MODE_HYPERY_STD);
        CHECK(feed_model(&t, &car, in, 300, true, level1, nullptr, SCRL_TORQUE_MODE_HYPERY_STD) == 300 &&
                  t.model_rejects == 0,
              "HYPERY_STD: level bits 1 go out, for each frame");
        CHECK(feed_model(&t, &car, in, 10, true, nullptr, nullptr, SCRL_TORQUE_MODE_HYPERY_STD) == 10,
              "HYPERY_STD: level bits of the car go out too");
        CHECK(feed_model(&t, &car, in, 10, true, level2, nullptr, SCRL_TORQUE_MODE_HYPERY_STD) == 0 &&
                  t.model_rejects == 10 && t.last_block == ScrlTorqueBlock::TxDenied,
              "HYPERY_STD: level bits 2 do not go out");
        // The model has its own rules: the board adds no AP gate.
        ScrlTorqueInput off = in;
        off.das_ap_state = 2;
        CHECK(feed_model(&t, &car, off, 100, true, level1, nullptr, SCRL_TORQUE_MODE_HYPERY_STD) == 100,
              "HYPERY_STD: the frame of the model goes out while DAS shows AP available, not active");
        CHECK(feed_model(&t, &car, in, 100, true, level1, nullptr, SCRL_TORQUE_MODE_HYPERY_STD_BURST) == 100,
              "HYPERY_STD_BURST: level bits 1 go out too");
    }
    CHECK(scrl_torque_mode_def(SCRL_TORQUE_MODE_PROMPT)->burst_ms == 1000 &&
              scrl_torque_mode_def(SCRL_TORQUE_MODE_EARLY)->burst_ms == 1000,
          "PROMPT and EARLY have bursts of 1000 ms");
    CHECK(scrl_torque_mode_def(SCRL_TORQUE_MODE_MAX + 1u) == scrl_torque_mode_def(SCRL_TORQUE_MODE_OFF) &&
              scrl_torque_mode_def(255) == scrl_torque_mode_def(SCRL_TORQUE_MODE_OFF),
          "a mode above the maximum has the row of OFF");

    // PROMPT_090: a burst of 1500 ms is 150 echoes at 10 ms a frame, and the rest is 150 frames.
    {
        ScrlTorque t = {};
        Car car;
        ScrlTorqueInput in = open_input();
        in.mode = SCRL_TORQUE_MODE_PROMPT_090;
        feed(&t, &car, in, SCRL_TORQUE_PROOF_FRAMES - 1);
        for (int burst = 0; burst < 3; burst++) {
            CHECK(feed(&t, &car, in, 150) == 150, "PROMPT_090, burst %d: 150 echoes", burst);
            CHECK(feed(&t, &car, in, 150) == 0 && t.last_block == ScrlTorqueBlock::Rest,
                  "PROMPT_090, burst %d: 150 frames of rest", burst);
        }
        CHECK(t.answer_count == 3 && t.sent_count == 450, "PROMPT_090: %u answers, %u echoes", (unsigned)t.answer_count,
              (unsigned)t.sent_count);
        // It does not answer the early state.
        in.das_hands_on = SCRL_TORQUE_EARLY_STATE;
        CHECK(feed(&t, &car, in, 10000 / CAR_MS) == 0 && t.last_block == ScrlTorqueBlock::NoPrompt,
              "PROMPT_090: no echo in 10 s of state 2");
    }

    // The count of answers: one for each burst.
    {
        ScrlTorque t = {};
        Car car;
        const ScrlTorqueInput in = open_input();
        feed(&t, &car, in, SCRL_TORQUE_PROOF_FRAMES - 1);
        CHECK(t.answer_count == 0, "no answer before the first echo");
        feed(&t, &car, in, 1);
        CHECK(t.answer_count == 1, "the first echo is answer 1");
        feed(&t, &car, in, BURST_FRAMES - 1 + REST_FRAMES + 1);
        CHECK(t.answer_count == 2, "the next burst is answer 2, got %u", (unsigned)t.answer_count);
        // A send that fails is no answer.
        ScrlTorque f = {};
        Car car2;
        feed(&f, &car2, in, SCRL_TORQUE_PROOF_FRAMES - 1);
        uint8_t d[8], out[8];
        car2.next(d);
        CHECK(scrl_torque_step(&f, in, d, 8, car2.now, out), "an echo to send");
        scrl_torque_complete(&f, false, car2.now);
        CHECK(f.answer_count == 0 && f.sent_count == 0, "a send that fails is no answer");
    }

    // The model: a run with short gaps is one answer. A gap of 1 s starts the next answer.
    {
        ScrlTorque t = {};
        Car car;
        const ScrlTorqueInput in = open_input();
        feed_model(&t, &car, in, SCRL_TORQUE_PROOF_FRAMES - 1);
        for (int i = 0; i < 20; i++) {
            feed_model(&t, &car, in, 10);
            feed_model(&t, &car, in, 2, false);  // 20 ms with no model frame
        }
        CHECK(t.answer_count == 1 && t.sent_count == 200, "model: 20 runs with gaps of 20 ms are 1 answer, got %u",
              (unsigned)t.answer_count);
        feed_model(&t, &car, in, SCRL_TORQUE_ANSWER_GAP_MS / CAR_MS, false);
        feed_model(&t, &car, in, 5);
        CHECK(t.answer_count == 2, "model: an echo after 1 s of silence is answer 2, got %u", (unsigned)t.answer_count);
    }
}

int main(void) {
    test_proof();
    test_gates();
    test_frame();
    test_bursts();
    test_early();
    test_model();
    test_modes();
    printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
