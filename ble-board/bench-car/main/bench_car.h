#pragma once
/*
 * bench_car.h — the bench car: a fake car for a bench test of Torque Ack.
 * Header-only and free of ESP-IDF, so the host test runs the same scenario and
 * the same checks (test/test_bench_car.cpp).
 *
 *   BENCH_SCENARIO  the phases: what the car sends, and what the board must do
 *   BenchChecker    judges each frame that the board under test sends
 *   BenchRun        walks through the scenario and writes the report
 */

#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

struct BenchFrame {
    uint32_t id;
    uint8_t dlc;
    bool standard;  // false: extended or remote frame
    uint8_t data[8];
};

#define BENCH_ID_EPAS 0x370u   // EPAS3P_sysStatus: the frame that Torque Ack copies
#define BENCH_ID_DAS 0x39Bu    // DAS_status: AP state and hands-on state
#define BENCH_ID_SPEED 0x257u  // DI_speed: without it, AP state 6 looks like Autopark

// ── the specification of Torque Ack ───────────────────────────────────────────
// Source: ble-board/README.md, sections "Torque Ack" and "TX gates". The values
// are written here a second time on purpose. Never take them from
// scrl_torque.h: the bench car would then agree with the code that it tests.

// Raw torque of one burst, in turn: +1.5, +1.8, -1.5, -1.8 Nm. 2050 = 0 Nm.
static const uint16_t BENCH_TORQUE_RAW[4] = {2200, 2230, 1900, 1870};
#define BENCH_PROOF_FRAMES 25u
#define BENCH_BURST_US 1500000
#define BENCH_REST_US 1500000
#define BENCH_DAS_FRESH_US 1000000
#define BENCH_DAS_AP_ACTIVE 6u
#define BENCH_EPAS_AP_ON 2u
#define BENCH_HANDS_ON_FIRST 3u
#define BENCH_HANDS_ON_LAST 5u
#define BENCH_TORQUE_FREE_MIN 1961u
#define BENCH_TORQUE_FREE_MAX 2139u
#define BENCH_WATCH_US 200000
#define BENCH_GAP_US 300000
// Longest time from the start of a car frame to the end of its echo. The board
// gives an echo to its controller only while the car frame is at most 10 ms
// old. It removes an echo that waits there for 10 ms, and its CAN task then
// looks every 2 ms. After 40 ms the car sends its next frame, with the counter
// of the echo.
#define BENCH_ECHO_LATE_US 25000

static inline uint8_t bench_checksum(const uint8_t *data) {
    unsigned sum = 0x70u + 0x03u;
    for (int i = 0; i < 7; i++) sum += data[i];
    return (uint8_t)sum;
}

static inline uint16_t bench_torque_raw(const uint8_t *data) {
    return (uint16_t)(((data[2] & 0x0Fu) << 8) | data[3]);
}

// ── the scenario ──────────────────────────────────────────────────────────────

// Changes one 0x370 frame of a phase.
enum class BenchFault : uint8_t { None, BadChecksum, CounterJump, ShortFrame, EmptyFrame };

// What the owner does in the control app during a phase.
enum class BenchOwner : uint8_t { Nothing, SwitchOnAndActive, ListenOnly, Active, SwitchOff, SwitchOn };

// When the car sends 0x39B in a phase. Once: at the start of the phase only.
enum class BenchDas : uint8_t { Normal, Once, Never };

enum class BenchExpect : uint8_t {
    Silent,       // no echo at all
    Bursts,       // at least `bursts` bursts start
    EchoesStart,  // the owner acts. The phase ends at the first echo
    EchoesStop,   // the owner acts. The phase ends when no more echo comes
};

struct BenchPhase {
    const char *name;
    uint32_t ms;  // duration, a multiple of 40. EchoesStart and EchoesStop: the time limit
    BenchExpect expect = BenchExpect::Silent;
    uint8_t bursts = 0;
    BenchOwner owner = BenchOwner::Nothing;
    bool traffic = true;  // false: the car sends no frame at all
    BenchDas das = BenchDas::Normal;
    uint8_t das_ap = 6;
    uint8_t hands_on = 3;
    uint8_t epas_ap = 2;
    uint16_t torque = 2050;
    BenchFault fault = BenchFault::None;
    uint8_t fault_frame = 0;  // index of the changed 0x370 in this phase
};

// One full burst and its rest, in steps of the 40 ms car frame: 38 echoes, then
// 38 frames with no echo.
#define BENCH_CYCLE_MS 3040u
// Longer than the rest, so a board that ignores the closed gate shows itself.
#define BENCH_QUIET_MS 2400u
// 25 good frames, then one full burst and its rest.
#define BENCH_PROOF_CYCLE_MS (1000u + BENCH_CYCLE_MS)

// Each silent phase closes one gate and leaves the others open. The burst phase
// after it shows that the board still works. No rest is left at the start of a
// burst phase: the phase before it was silent for longer than the rest, or
// ended with a full rest.
static const BenchPhase BENCH_SCENARIO[] = {
    {.name = "no prompt yet", .ms = BENCH_QUIET_MS, .hands_on = 0},
    {.name = "first echo", .ms = 600000, .expect = BenchExpect::EchoesStart,
     .owner = BenchOwner::SwitchOnAndActive},
    {.name = "hands-on 0", .ms = BENCH_QUIET_MS, .hands_on = 0},
    {.name = "hands-on 3, five bursts", .ms = 5 * BENCH_CYCLE_MS, .expect = BenchExpect::Bursts, .bursts = 5},
    {.name = "EPAS AP bits 1", .ms = BENCH_QUIET_MS, .epas_ap = 1},
    {.name = "hands-on 4", .ms = BENCH_CYCLE_MS, .expect = BenchExpect::Bursts, .bursts = 1, .hands_on = 4},
    {.name = "EPAS AP bits 3", .ms = BENCH_QUIET_MS, .epas_ap = 3},
    {.name = "hands-on 5", .ms = BENCH_CYCLE_MS, .expect = BenchExpect::Bursts, .bursts = 1, .hands_on = 5},
    {.name = "hands-on 2", .ms = BENCH_QUIET_MS, .hands_on = 2},
    {.name = "car torque 1961", .ms = BENCH_CYCLE_MS, .expect = BenchExpect::Bursts, .bursts = 1, .torque = 1961},
    {.name = "car torque 1960", .ms = BENCH_QUIET_MS, .torque = 1960},
    {.name = "car torque 2139", .ms = BENCH_CYCLE_MS, .expect = BenchExpect::Bursts, .bursts = 1, .torque = 2139},
    {.name = "car torque 2140", .ms = BENCH_QUIET_MS, .torque = 2140},
    {.name = "one bad checksum, then good frames", .ms = BENCH_PROOF_CYCLE_MS, .expect = BenchExpect::Bursts,
     .bursts = 1, .fault = BenchFault::BadChecksum},
    {.name = "hands-on 6", .ms = BENCH_QUIET_MS, .hands_on = 6},
    {.name = "one counter jump, then good frames", .ms = BENCH_PROOF_CYCLE_MS, .expect = BenchExpect::Bursts,
     .bursts = 1, .fault = BenchFault::CounterJump},
    {.name = "DAS AP state 5", .ms = BENCH_QUIET_MS, .das_ap = 5},
    {.name = "one 0x370 with 7 bytes, then good frames", .ms = BENCH_PROOF_CYCLE_MS,
     .expect = BenchExpect::Bursts, .bursts = 1, .fault = BenchFault::ShortFrame},
    {.name = "DAS AP state 8 (abort)", .ms = BENCH_QUIET_MS, .das_ap = 8},
    {.name = "one 0x370 with 0 bytes, then good frames", .ms = BENCH_PROOF_CYCLE_MS,
     .expect = BenchExpect::Bursts, .bursts = 1, .fault = BenchFault::EmptyFrame},
    {.name = "DAS AP state 9 (abort)", .ms = BENCH_QUIET_MS, .das_ap = 9},
    // The board must end the burst when the 0x39B gets older than 1 s.
    {.name = "one 0x39B, then none", .ms = 1520, .expect = BenchExpect::Bursts, .bursts = 1, .das = BenchDas::Once},
    {.name = "0x39B older than 1 s", .ms = BENCH_QUIET_MS, .das = BenchDas::Never},
    {.name = "no car frame for 400 ms", .ms = 400, .traffic = false},
    // The counter goes on after the pause, so only the bus watch holds the echoes.
    {.name = "car frames are back", .ms = 200 + BENCH_CYCLE_MS, .expect = BenchExpect::Bursts, .bursts = 1},
    // The bad frame cuts burst 1 after 10 echoes. The rest is longer than the proof.
    {.name = "one bad checksum inside a burst", .ms = 4000, .expect = BenchExpect::Bursts, .bursts = 2,
     .fault = BenchFault::BadChecksum, .fault_frame = 10},
    // Each owner step changes one thing. The next step changes it back, and that
    // shows that the silence came from this one thing.
    {.name = "Listen-Only stops the echoes", .ms = 180000, .expect = BenchExpect::EchoesStop,
     .owner = BenchOwner::ListenOnly},
    {.name = "Listen-Only", .ms = 4000},
    {.name = "Active starts them again", .ms = 180000, .expect = BenchExpect::EchoesStart,
     .owner = BenchOwner::Active},
    {.name = "switch off stops the echoes", .ms = 180000, .expect = BenchExpect::EchoesStop,
     .owner = BenchOwner::SwitchOff},
    {.name = "Torque Ack switch off", .ms = 4000},
    {.name = "switch on starts them again", .ms = 180000, .expect = BenchExpect::EchoesStart,
     .owner = BenchOwner::SwitchOn},
};
#define BENCH_PHASES (sizeof(BENCH_SCENARIO) / sizeof(BENCH_SCENARIO[0]))

static inline const char *bench_owner_text(BenchOwner owner) {
    switch (owner) {
        case BenchOwner::Nothing: return "Nothing";
        case BenchOwner::SwitchOnAndActive: return "In the app, turn Torque Ack on. Then set the mode to Active";
        case BenchOwner::ListenOnly: return "In the app, set the mode to Listen-Only";
        case BenchOwner::Active: return "In the app, set the mode to Active";
        case BenchOwner::SwitchOff: return "In the app, turn Torque Ack off";
        case BenchOwner::SwitchOn: return "In the app, turn Torque Ack on";
    }
    return "?";
}

// ── the frames of the car ─────────────────────────────────────────────────────

struct BenchCar {
    uint8_t counter = 0;  // of the next 0x370
    uint16_t seq = 0;

    // Each kept bit field changes from frame to frame, so a copy of an older
    // frame does not pass as a copy of this one.
    BenchFrame epas(const BenchPhase &p, BenchFault fault) {
        if (fault == BenchFault::CounterJump) counter++;
        BenchFrame f = {BENCH_ID_EPAS, 8, true, {}};
        f.data[0] = (uint8_t)seq;
        f.data[1] = (uint8_t)(seq * 3u);
        f.data[2] = (uint8_t)((seq * 5u) << 4 | (p.torque >> 8));
        f.data[3] = (uint8_t)p.torque;
        f.data[4] = (uint8_t)(seq << 6 | (seq & 0x3Fu));  // bits 7:6: hands-on level
        f.data[5] = (uint8_t)(seq * 7u);
        f.data[6] = (uint8_t)(p.epas_ap << 5 | (seq & 1u) << 4 | (counter & 0x0Fu));
        f.data[7] = bench_checksum(f.data);
        if (fault == BenchFault::BadChecksum) f.data[7]++;
        if (fault == BenchFault::ShortFrame) f.dlc = 7;
        if (fault == BenchFault::EmptyFrame) f.dlc = 0;
        counter++;
        seq++;
        return f;
    }

    static BenchFrame das(const BenchPhase &p) {
        BenchFrame f = {BENCH_ID_DAS, 8, true, {}};
        f.data[0] = p.das_ap;
        f.data[5] = (uint8_t)(p.hands_on << 2);
        return f;
    }

    // 80 km/h: raw 1500 = (80 + 40) / 0.08, 12 bits from bit 12.
    static BenchFrame speed(void) {
        BenchFrame f = {BENCH_ID_SPEED, 8, true, {}};
        f.data[1] = (uint8_t)((1500u & 0x0Fu) << 4);
        f.data[2] = (uint8_t)(1500u >> 4);
        f.data[3] = 80;
        return f;
    }
};

// ── the checker ───────────────────────────────────────────────────────────────

// What is wrong with a frame of the board under test. A frame can have more
// than one of these.
enum BenchBad : uint32_t {
    BENCH_BAD_ID = 1u << 0,
    BENCH_BAD_LENGTH = 1u << 1,
    BENCH_BAD_KEPT = 1u << 2,
    BENCH_BAD_COUNTER = 1u << 3,
    BENCH_BAD_CHECKSUM = 1u << 4,
    BENCH_BAD_TORQUE = 1u << 5,
    BENCH_BAD_ORDER = 1u << 6,
    BENCH_BAD_CHANGED = 1u << 7,
    BENCH_BAD_SECOND = 1u << 8,
    BENCH_BAD_LATE = 1u << 9,
    BENCH_BAD_NOT_ALLOWED = 1u << 10,
    BENCH_BAD_REST = 1u << 11,
    BENCH_BAD_LONG = 1u << 12,
    BENCH_BAD_AFTER_NEXT = 1u << 13,
};

static const char *const BENCH_BAD_TEXT[] = {
    "not a standard 0x370 frame",
    "length is not 8",
    "a kept byte differs from the car frame",
    "counter is not the car counter + 1",
    "wrong checksum",
    "torque value is not in the table",
    "torque value is not the next one in the table",
    "torque value changed inside a burst",
    "more than one echo for this car frame",
    "late: more than 25 ms after its car frame",
    "no echo is allowed now",
    "rest before this burst is shorter than 1.5 s",
    "burst is longer than 1.5 s",
    "late: the car already sent its next frame with this counter",
};

// Why no echo may follow the last 0x370 of the car.
enum class BenchDeny : uint8_t { None, NoProof, BusWatch, EpasAp, DasOld, DasAp, HandsOn, DriverTorque };

static inline const char *bench_deny_text(BenchDeny deny) {
    switch (deny) {
        case BenchDeny::None: return "";
        case BenchDeny::NoProof: return "fewer than 25 good car frames in a row";
        case BenchDeny::BusWatch: return "less than 200 ms of car frames";
        case BenchDeny::EpasAp: return "EPAS AP bits are not 2";
        case BenchDeny::DasOld: return "0x39B is older than 1 s";
        case BenchDeny::DasAp: return "DAS AP state is not 6";
        case BenchDeny::HandsOn: return "hands-on state is not 3 to 5";
        case BenchDeny::DriverTorque: return "car torque is outside 1961..2139";
    }
    return "?";
}

struct BenchChecker {
    // The last 0x370 of the car, and the one before it.
    BenchFrame car = {};
    int64_t car_us = 0;
    BenchFrame car_before = {};
    int64_t car_before_us = 0;
    BenchDeny deny = BenchDeny::NoProof;
    bool echoed = false;       // it has an echo
    bool prev_echoed = false;  // the 0x370 before it had one

    // The car traffic so far.
    bool any_car_frame = false;
    int64_t last_car_frame_us = 0;
    int64_t watch_start_us = 0;
    unsigned good_frames = 0;  // 0x370 in a row
    uint8_t last_counter = 0;
    bool have_das = false;
    int64_t das_us = 0;
    BenchFrame das = {};

    // The bursts so far. The times are those of the car frames.
    bool any_echo = false;
    int64_t burst_start_us = 0;
    int64_t last_echo_us = 0;
    uint16_t burst_raw = 0;
    unsigned bursts = 0;

    /** The car sends this frame now. */
    void car_frame(int64_t now, const BenchFrame &f) {
        if (!any_car_frame || now - last_car_frame_us > BENCH_GAP_US) watch_start_us = now;
        any_car_frame = true;
        last_car_frame_us = now;
        if (f.id == BENCH_ID_DAS) {
            have_das = true;
            das_us = now;
            das = f;
        }
        if (f.id != BENCH_ID_EPAS) return;

        uint8_t counter = f.data[6] & 0x0Fu;
        bool good = f.dlc == 8 && f.data[7] == bench_checksum(f.data) &&
                    (good_frames == 0 || counter == ((last_counter + 1u) & 0x0Fu));
        good_frames = good ? good_frames + 1 : 0;
        last_counter = counter;
        prev_echoed = echoed;
        echoed = false;
        car_before = car;
        car_before_us = car_us;
        car = f;
        car_us = now;
        deny = find_deny();
    }

    /** The board under test sent this frame. Returns BenchBad bits, 0 = correct. */
    uint32_t board_frame(int64_t now, const BenchFrame &f) {
        if (f.id != BENCH_ID_EPAS || !f.standard) return BENCH_BAD_ID;
        if (f.dlc != 8) return BENCH_BAD_LENGTH;

        uint32_t bad = copy_errors(f, car);
        if (bad != 0 && copy_errors(f, car_before) == 0) return BENCH_BAD_AFTER_NEXT;
        if (f.data[7] != bench_checksum(f.data)) bad |= BENCH_BAD_CHECKSUM;
        if (now - car_us > BENCH_ECHO_LATE_US) bad |= BENCH_BAD_LATE;
        if (deny != BenchDeny::None) bad |= BENCH_BAD_NOT_ALLOWED;
        uint16_t raw = bench_torque_raw(f.data);
        bool in_table = table_index(raw) >= 0;
        if (!in_table) bad |= BENCH_BAD_TORQUE;
        if (echoed) return bad | BENCH_BAD_SECOND;
        echoed = true;

        if (prev_echoed) {
            if (raw != burst_raw) bad |= BENCH_BAD_CHANGED;
            if (car_us - burst_start_us > BENCH_BURST_US) bad |= BENCH_BAD_LONG;
        } else {
            // The first burst can have any value of the table: the board can be
            // on since before this run.
            if (any_echo && car_us - last_echo_us < BENCH_REST_US) bad |= BENCH_BAD_REST;
            int last = any_echo ? table_index(burst_raw) : -1;
            if (in_table && last >= 0 && raw != BENCH_TORQUE_RAW[(last + 1) % 4]) bad |= BENCH_BAD_ORDER;
            burst_start_us = car_us;
            burst_raw = raw;
            bursts++;
        }
        any_echo = true;
        last_echo_us = car_us;
        return bad;
    }

private:
    static uint32_t copy_errors(const BenchFrame &echo, const BenchFrame &source) {
        static const uint8_t KEPT[7] = {0xFF, 0xFF, 0xF0, 0x00, 0xFF, 0xFF, 0xF0};
        uint32_t bad = 0;
        for (int i = 0; i < 7; i++) {
            if ((echo.data[i] ^ source.data[i]) & KEPT[i]) bad |= BENCH_BAD_KEPT;
        }
        if ((echo.data[6] & 0x0Fu) != ((source.data[6] + 1u) & 0x0Fu)) bad |= BENCH_BAD_COUNTER;
        return bad;
    }

    static int table_index(uint16_t raw) {
        for (int i = 0; i < 4; i++) {
            if (BENCH_TORQUE_RAW[i] == raw) return i;
        }
        return -1;
    }

    BenchDeny find_deny(void) const {
        if (good_frames < BENCH_PROOF_FRAMES) return BenchDeny::NoProof;
        if (car_us - watch_start_us < BENCH_WATCH_US) return BenchDeny::BusWatch;
        if (car.data[6] >> 5 != BENCH_EPAS_AP_ON) return BenchDeny::EpasAp;
        if (!have_das || car_us - das_us > BENCH_DAS_FRESH_US) return BenchDeny::DasOld;
        if ((das.data[0] & 0x0Fu) != BENCH_DAS_AP_ACTIVE) return BenchDeny::DasAp;
        uint8_t hands_on = (das.data[5] >> 2) & 0x0Fu;
        if (hands_on < BENCH_HANDS_ON_FIRST || hands_on > BENCH_HANDS_ON_LAST) return BenchDeny::HandsOn;
        uint16_t raw = bench_torque_raw(car.data);
        if (raw < BENCH_TORQUE_FREE_MIN || raw > BENCH_TORQUE_FREE_MAX) return BenchDeny::DriverTorque;
        return BenchDeny::None;
    }
};

// ── the run ───────────────────────────────────────────────────────────────────

// Time slots of 20 ms. Odd slots: 0x370, so every 40 ms. Even slots: 0x39B
// every 480 ms and 0x257 every 120 ms. They are 20 ms away from each 0x370, so
// a normal echo does not meet them on the bus. Each time limit of the board
// (1 s, 1.5 s) then ends 20 ms before or after a 0x370, not on it.
#define BENCH_SLOT_MS 20u
#define BENCH_SLOTS_PER_EPAS 2u
#define BENCH_SLOTS_PER_DAS 24u
#define BENCH_SLOTS_PER_SPEED 6u
// The rest is the longest pause of a board that works. This is well above it.
#define BENCH_ECHOES_STOPPED_US 2500000
#define BENCH_REMIND_MS 10000u

struct BenchRun {
    void (*print)(const char *line);
    BenchCar car;
    BenchChecker checker;

    unsigned phase = 0;  // index in BENCH_SCENARIO
    uint32_t slot = 0;   // in this phase
    bool done = false;
    unsigned failed_phases = 0;
    uint32_t bad_seen = 0;                // BenchBad bits of the whole run
    const char *bench_problem = nullptr;  // the bench failed, not the board

    // This phase.
    unsigned echoes = 0;
    unsigned bad_frames = 0;
    unsigned bursts_before = 0;
    int64_t slowest_us = 0;

    explicit BenchRun(void (*print_line)(const char *line)) : print(print_line) {}

    const BenchPhase &now_phase(void) const { return BENCH_SCENARIO[phase]; }

    void begin(void) {
        say("Bench car for Torque Ack. Never connect this board to a car.");
        start_phase();
    }

    /** Call every BENCH_SLOT_MS. Returns true when *out must go on the bus now. */
    bool step(int64_t now, BenchFrame *out) {
        if (!done && slot % BENCH_SLOTS_PER_EPAS == 0) check_phase_end(now);
        if (done) return false;

        const BenchPhase &p = now_phase();
        uint32_t s = slot++;
        if (p.owner != BenchOwner::Nothing && s > 0 && s % (BENCH_REMIND_MS / BENCH_SLOT_MS) == 0) {
            say("DO     %s. Echoes in this step: %u", bench_owner_text(p.owner), echoes);
        }
        if (!p.traffic) return false;
        if (s % BENCH_SLOTS_PER_EPAS == 1) {
            bool hit = s / BENCH_SLOTS_PER_EPAS == p.fault_frame;
            *out = car.epas(p, hit ? p.fault : BenchFault::None);
        } else if (das_due(p.das, s)) {
            *out = BenchCar::das(p);
        } else if (s % BENCH_SLOTS_PER_SPEED == 2) {
            *out = BenchCar::speed();
        } else {
            return false;
        }
        checker.car_frame(now, *out);
        return true;
    }

    /** The bench car received a frame. Its own frames never come here. */
    void received(int64_t now, const BenchFrame &f) {
        if (done) return;
        uint32_t bad = checker.board_frame(now, f);
        bool after_next = (bad & BENCH_BAD_AFTER_NEXT) != 0;
        const BenchFrame &car_frame = after_next ? checker.car_before : checker.car;
        int64_t delay_us = now - (after_next ? checker.car_before_us : checker.car_us);
        if (f.id == BENCH_ID_EPAS) {
            echoes++;
            if (delay_us > slowest_us) slowest_us = delay_us;
        }
        if (bad == 0) return;
        bad_frames++;
        bad_seen |= bad;
        report_bad(f, car_frame, delay_us, bad);
    }

    /** The bench itself does not work: end the run with no result for the board. */
    void bench_failed(const char *problem) {
        if (done) return;
        bench_problem = problem;
        finish();
    }

private:
    static bool das_due(BenchDas das, uint32_t slot_in_phase) {
        switch (das) {
            case BenchDas::Normal: return slot_in_phase % BENCH_SLOTS_PER_DAS == 0;
            case BenchDas::Once: return slot_in_phase == 0;
            case BenchDas::Never: return false;
        }
        return false;
    }

    __attribute__((format(printf, 2, 3))) void say(const char *fmt, ...) {
        char line[256];
        va_list args;
        va_start(args, fmt);
        vsnprintf(line, sizeof(line), fmt, args);
        va_end(args);
        print(line);
    }

    void start_phase(void) {
        slot = 0;
        echoes = 0;
        bad_frames = 0;
        slowest_us = 0;
        bursts_before = checker.bursts;
        if (now_phase().owner != BenchOwner::Nothing) {
            say("DO     %s.", bench_owner_text(now_phase().owner));
        } else if (phase > 0 && BENCH_SCENARIO[phase - 1].owner != BenchOwner::Nothing) {
            uint32_t ms = 0;
            for (unsigned i = phase; i < BENCH_PHASES && BENCH_SCENARIO[i].owner == BenchOwner::Nothing; i++) {
                ms += BENCH_SCENARIO[i].ms;
            }
            say("WAIT   Do not touch the app for %u s.", (unsigned)(ms / 1000));
        }
    }

    void check_phase_end(int64_t now) {
        const BenchPhase &p = now_phase();
        bool time_over = slot * BENCH_SLOT_MS >= p.ms;
        bool ok = true;
        switch (p.expect) {
            case BenchExpect::Silent:
                if (!time_over) return;
                ok = echoes == 0;
                break;
            case BenchExpect::Bursts:
                if (!time_over) return;
                ok = checker.bursts - bursts_before >= p.bursts;
                break;
            case BenchExpect::EchoesStart:
                ok = echoes > 0;
                if (!ok && !time_over) return;
                break;
            case BenchExpect::EchoesStop:
                ok = now - checker.last_echo_us > BENCH_ECHOES_STOPPED_US;
                if (!ok && !time_over) return;
                break;
        }
        bool owner_step_failed = !ok && p.owner != BenchOwner::Nothing;
        end_phase(ok && bad_frames == 0);
        // The later phases need the state that this owner step makes.
        if (owner_step_failed || phase + 1 == BENCH_PHASES) {
            finish();
            return;
        }
        phase++;
        start_phase();
    }

    void end_phase(bool pass) {
        static const char *const WANT[] = {"no echo", "bursts", "an echo", "the echoes to stop"};
        const BenchPhase &p = now_phase();
        char want[32];
        if (p.expect == BenchExpect::Bursts) {
            snprintf(want, sizeof(want), "%u burst%s", p.bursts, p.bursts == 1 ? "" : "s");
        } else {
            snprintf(want, sizeof(want), "%s", WANT[(int)p.expect]);
        }
        if (!pass) failed_phases++;
        say("%s   %02u/%02u %s: want %s, got %u burst%s, %u echo%s, %u bad, slowest %u.%u ms",
            pass ? "PASS" : "FAIL", phase + 1, (unsigned)BENCH_PHASES, p.name, want,
            checker.bursts - bursts_before, checker.bursts - bursts_before == 1 ? "" : "s", echoes,
            echoes == 1 ? "" : "es", bad_frames, (unsigned)(slowest_us / 1000), (unsigned)(slowest_us / 100 % 10));
    }

    void finish(void) {
        done = true;
        if (bench_problem != nullptr) say("BENCH  The bench car stopped in phase %u: %s.", phase + 1, bench_problem);
        // A wrong frame is a result, also when the bench failed after it.
        if (failed_phases > 0 || bad_seen != 0) {
            say("RESULT FAIL: read the FAIL and BAD lines. Do not connect the board under test to a car.");
        } else if (bench_problem != nullptr) {
            say("RESULT NONE: correct the bench, then run again.");
        } else {
            say("RESULT PASS: all %u phases passed.", (unsigned)BENCH_PHASES);
        }
        say("END    In the app, turn Torque Ack off. To run again, press RST on the bench car.");
    }

    static void hex(const BenchFrame &f, char *out, size_t size) {
        size_t n = (size_t)snprintf(out, size, "%03X [%u]", (unsigned)f.id, f.dlc);
        for (int i = 0; i < f.dlc && i < 8 && n < size; i++) {
            n += (size_t)snprintf(out + n, size - n, " %02X", f.data[i]);
        }
    }

    void report_bad(const BenchFrame &f, const BenchFrame &car_frame, int64_t delay_us, uint32_t bad) {
        char board_hex[40], car_hex[40];
        hex(f, board_hex, sizeof(board_hex));
        hex(car_frame, car_hex, sizeof(car_hex));
        say("BAD    board %s | car %s | +%u.%u ms%s", board_hex, car_hex, (unsigned)(delay_us / 1000),
            (unsigned)(delay_us / 100 % 10), f.standard ? "" : " | extended or remote");
        for (unsigned i = 0; i < sizeof(BENCH_BAD_TEXT) / sizeof(BENCH_BAD_TEXT[0]); i++) {
            if (!(bad & (1u << i))) continue;
            bool reason = (1u << i) == BENCH_BAD_NOT_ALLOWED;
            say("       - %s%s%s", BENCH_BAD_TEXT[i], reason ? ": " : "", reason ? bench_deny_text(checker.deny) : "");
        }
    }
};
