/*
 * test_bench_car.cpp — host test of the bench car (ble-board/bench-car/main/bench_car.h).
 * The scenario runs against the real frame path of the BLE board: scrl_proc.cpp
 * with scrl_torque.h and fsd_handler.cpp. Then a copy of the board with one
 * defect at a time runs, and the bench car must fail each one.
 * Build + run: make -C test check
 */

#include <functional>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#include "bench_car.h"
#include "esp_timer.h"
#include "scrl_can.h"
#include "scrl_logbuf.h"
#include "scrl_proc.h"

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

// ── what scrl_proc.cpp needs from the board ───────────────────────────────────

static int64_t g_time_us = 1000000;
static std::vector<CanFrame> g_sent;
static bool g_can_restart = false;  // the CAN task of the board must restart its controller

int64_t esp_timer_get_time(void) { return g_time_us; }
void scrl_log(const char *, ...) {}
void scrl_can_set_torque_bus(void) { g_can_restart = true; }
bool scrl_can_echo_pending(void) { return false; }  // each echo leaves at once
void scrl_can_get_info(ScrlCanInfo *out) { *out = {}; }
bool scrl_can_send(const CanFrame &frame) {
    if (!scrl_proc_active()) return false;
    g_sent.push_back(frame);
    return true;
}
bool scrl_can_send_torque(const CanFrame &frame) { return scrl_can_send(frame); }

// ── the bench: bench car, bus, board, owner ───────────────────────────────────

struct Sent {
    int64_t after_us;  // from the start of the car frame to the end of this frame
    BenchFrame frame;
};

// What a defect sees for each 0x370 of the car. It changes `sent`, the frames
// of the correct board for this car frame.
struct Moment {
    const BenchPhase &phase;
    unsigned index;  // of this 0x370 in the phase
    const BenchFrame &car;
    const BenchFrame &car_before;
    uint16_t next_raw;  // torque of the next correct burst
    std::vector<Sent> &sent;
};
using Defect = std::function<void(Moment &)>;

struct Setup {
    Defect defect = nullptr;
    int64_t board_delay_us = 100;                    // from reception to the send
    bool on_before = false;                          // the board is Active and on since before the run
    BenchOwner deaf_to = BenchOwner::Nothing;        // the board does not react to this owner step
    bool owner_acts = true;
    int64_t bench_fails_at_us = 0;
};

struct Report {
    std::vector<std::string> lines;
    uint32_t bad_seen;

    bool has(const std::string &text) const {
        for (const std::string &l : lines) {
            if (l.find(text) != std::string::npos) return true;
        }
        return false;
    }
    bool has_phase(const char *verdict, const char *name) const {
        for (const std::string &l : lines) {
            if (l.rfind(verdict, 0) == 0 && l.find(std::string(" ") + name + ": want") != std::string::npos) return true;
        }
        return false;
    }
    bool passed(void) const { return has("RESULT PASS"); }
    bool failed(void) const { return has("RESULT FAIL"); }
};

static std::vector<std::string> g_lines;

static void owner_step(BenchOwner owner) {
    ScrlSettings s = scrl_proc_get_settings();
    switch (owner) {
        case BenchOwner::Nothing: return;
        case BenchOwner::SwitchOnAndActive: s.torque = true; s.op_mode = OpMode_Active; break;
        case BenchOwner::ListenOnly: s.op_mode = OpMode_ListenOnly; break;
        case BenchOwner::Active: s.op_mode = OpMode_Active; break;
        case BenchOwner::SwitchOff: s.torque = false; break;
        case BenchOwner::SwitchOn: s.torque = true; break;
    }
    if (s.op_mode != scrl_proc_get_settings().op_mode) g_can_restart = true;
    scrl_proc_set_settings(s, false);
}

static Report run_bench(const Setup &setup = {}) {
    ScrlSettings settings = scrl_settings_defaults();
    if (setup.on_before) {
        settings.torque = true;
        settings.op_mode = OpMode_Active;
    }
    scrl_proc_init(settings, 0);
    g_lines.clear();
    BenchRun run([](const char *line) { g_lines.push_back(line); });
    run.begin();

    struct Due { int64_t at_us; BenchFrame frame; };
    std::vector<Due> on_bus;
    BenchFrame car = {}, car_before = {};
    unsigned phase = 0, index = 0;
    int64_t phase_start = 0;
    int64_t start = g_time_us + 2000000;  // after the last run: the board sees a gap
    bool owner_done = false;

    for (int64_t slot = start; !run.done; slot += BENCH_SLOT_MS * 1000) {
        std::vector<Due> later;
        for (const Due &due : on_bus) {
            if (due.at_us <= slot) run.received(due.at_us, due.frame);
            else later.push_back(due);
        }
        on_bus = later;
        g_time_us = slot;
        if (setup.bench_fails_at_us && slot - start >= setup.bench_fails_at_us) run.bench_failed("test");

        BenchFrame f;
        bool send = run.step(slot, &f);
        if (run.done) break;
        if (slot == start || run.phase != phase) {
            phase = run.phase;
            phase_start = slot;
            index = 0;
            owner_done = false;
        }
        BenchOwner owner = run.now_phase().owner;
        if (setup.owner_acts && !owner_done && slot - phase_start >= 1300000) {
            owner_done = true;
            if (owner != setup.deaf_to) owner_step(owner);
        }
        if (!send) continue;

        CanFrame rx = {};
        rx.id = f.id;
        rx.dlc = f.dlc;
        memcpy(rx.data, f.data, f.dlc);
        g_time_us = slot + 250;  // the end of the car frame
        rx.rx_ms = (uint32_t)(g_time_us / 1000);
        g_time_us += setup.board_delay_us;
        g_sent.clear();
        scrl_proc_handle_frame(rx, false);
        if (g_can_restart) scrl_proc_note_can_restart();
        g_can_restart = false;

        std::vector<Sent> sent;
        for (const CanFrame &out : g_sent) {
            BenchFrame b = {out.id, out.dlc, out.ext == 0 && out.req == 0, {}};
            memcpy(b.data, out.data, 8);
            sent.push_back({g_time_us + 250 - slot, b});
        }
        if (f.id == BENCH_ID_EPAS) {
            car_before = car;
            car = f;
            if (setup.defect) {
                uint16_t next_raw = 2200;
                for (int i = 0; i < 4; i++) {
                    if (run.checker.any_echo && BENCH_TORQUE_RAW[i] == run.checker.burst_raw)
                        next_raw = BENCH_TORQUE_RAW[(i + 1) % 4];
                }
                Moment m = {run.now_phase(), index, car, car_before, next_raw, sent};
                setup.defect(m);
            }
            index++;
        }
        for (const Sent &s : sent) on_bus.push_back({slot + s.after_us, s.frame});
    }
    return {g_lines, run.bad_seen};
}

static void print_report(const Report &r) {
    for (const std::string &l : r.lines) printf("    %s\n", l.c_str());
}

// An echo as the README of the board describes it.
static BenchFrame echo_of(const BenchFrame &car, unsigned raw) {
    BenchFrame e = car;
    e.dlc = 8;
    e.data[2] = (uint8_t)((car.data[2] & 0xF0) | raw >> 8);
    e.data[3] = (uint8_t)raw;
    e.data[6] = (uint8_t)((car.data[6] & 0xF0) | ((car.data[6] + 1) & 0x0F));
    e.data[7] = bench_checksum(e.data);
    return e;
}

static bool in_phase(const Moment &m, const char *name) { return strcmp(m.phase.name, name) == 0; }

// The board sends an echo with this torque after this car frame, and nothing else.
static Defect extra_echo(const char *phase, unsigned index) {
    return [=](Moment &m) {
        if (in_phase(m, phase) && m.index == index) m.sent = {{600, echo_of(m.car, m.next_raw)}};
    };
}

// Changes the bytes of each echo of the correct board, then corrects the checksum.
static Defect change_echo(std::function<void(BenchFrame &)> change) {
    return [=](Moment &m) {
        for (Sent &s : m.sent) {
            change(s.frame);
            s.frame.data[7] = bench_checksum(s.frame.data);
        }
    };
}

static uint32_t bad_of(Defect defect) {
    Setup setup;
    setup.defect = defect;
    Report r = run_bench(setup);
    CHECK(r.failed() && !r.passed(), "a board with a defect must not pass");
    return r.bad_seen;
}

// ── tests ─────────────────────────────────────────────────────────────────────

static void test_correct_board(void) {
    printf("the board as it is\n");
    struct Case { const char *name; int64_t delay_us; bool on_before; };
    static const Case cases[] = {
        {"fast board", 100, false}, {"slow board", 8000, false}, {"board on since before the run", 1000, true}};
    for (const Case &c : cases) {
        Setup setup;
        setup.board_delay_us = c.delay_us;
        setup.on_before = c.on_before;
        Report r = run_bench(setup);
        CHECK(r.passed() && !r.failed() && r.bad_seen == 0, "%s: bad %x", c.name, (unsigned)r.bad_seen);
        for (const BenchPhase &p : BENCH_SCENARIO) CHECK(r.has_phase("PASS", p.name), "%s: %s", c.name, p.name);
        if (!r.passed()) print_report(r);
    }
}

// The board gives no echo of a car frame that is older than 10 ms (TORQUE_SOURCE_MAX_AGE_MS in scrl_proc.cpp).
// A board that needs longer stays silent, and the bench car reports the missing echoes.
static void test_too_slow_board(void) {
    printf("a board that is too slow sends nothing\n");
    Setup setup;
    setup.board_delay_us = 12000;
    Report r = run_bench(setup);
    CHECK(r.failed() && !r.passed() && r.bad_seen == 0, "too slow: no bad echo, bad %x", (unsigned)r.bad_seen);
    CHECK(r.has_phase("FAIL", "first echo"), "too slow: the first echo is missing");
}

static void test_wrong_echoes(void) {
    printf("wrong echoes\n");
    struct Case { const char *name; uint32_t want; Defect defect; };
    const std::vector<Case> cases = {
        {"torque 2201", BENCH_BAD_TORQUE,
         change_echo([](BenchFrame &e) { if (bench_torque_raw(e.data) == 2200) e.data[3]++; })},
        {"counter not + 1", BENCH_BAD_COUNTER,
         change_echo([](BenchFrame &e) { e.data[6] = (uint8_t)((e.data[6] & 0xF0) | ((e.data[6] - 1) & 0x0F)); })},
        {"wrong checksum", BENCH_BAD_CHECKSUM,
         [](Moment &m) { for (Sent &s : m.sent) s.frame.data[7]++; }},
        {"hands-on bits set to 1", BENCH_BAD_KEPT,
         change_echo([](BenchFrame &e) { e.data[4] = (uint8_t)((e.data[4] & 0x3F) | 0x40); })},
        {"byte 0", BENCH_BAD_KEPT, change_echo([](BenchFrame &e) { e.data[0] ^= 0x01; })},
        {"byte 1", BENCH_BAD_KEPT, change_echo([](BenchFrame &e) { e.data[1] ^= 0x80; })},
        {"byte 2 high nibble", BENCH_BAD_KEPT, change_echo([](BenchFrame &e) { e.data[2] ^= 0x10; })},
        {"byte 5", BENCH_BAD_KEPT, change_echo([](BenchFrame &e) { e.data[5] ^= 0x10; })},
        {"byte 6 high nibble", BENCH_BAD_KEPT, change_echo([](BenchFrame &e) { e.data[6] ^= 0x10; })},
        {"always the first torque value", BENCH_BAD_ORDER,
         change_echo([](BenchFrame &e) { e.data[2] = (uint8_t)((e.data[2] & 0xF0) | 2200 >> 8); e.data[3] = 2200 & 0xFF; })},
        {"other torque inside a burst", BENCH_BAD_CHANGED,
         [](Moment &m) {
             if (m.index == 10 && in_phase(m, "hands-on 3, five bursts")) m.sent[0].frame = echo_of(m.car, m.next_raw);
         }},
        {"the same echo two times", BENCH_BAD_SECOND,
         [](Moment &m) { if (!m.sent.empty()) m.sent.push_back({900, m.sent[0].frame}); }},
        {"echo after 32 ms", BENCH_BAD_LATE,
         [](Moment &m) { for (Sent &s : m.sent) s.after_us = 32000; }},
        {"echo after the next car frame", BENCH_BAD_AFTER_NEXT,
         [](Moment &m) { for (Sent &s : m.sent) s.after_us = 45000; }},
        {"a scroll tick", BENCH_BAD_ID,
         [](Moment &m) { if (m.index == 5) m.sent.push_back({900, {0x3C2, 8, true, {}}}); }},
        {"extended 0x370", BENCH_BAD_ID,
         [](Moment &m) { if (!m.sent.empty()) m.sent.push_back({900, {0x370, 8, false, {}}}); }},
    };
    for (const Case &c : cases) {
        uint32_t bad = bad_of(c.defect);
        CHECK(bad == c.want, "%s: want %x, got %x", c.name, (unsigned)c.want, (unsigned)bad);
    }

    // These defects break more than one rule.
    CHECK(bad_of([](Moment &m) { if (!m.sent.empty()) m.sent.push_back({900, echo_of(m.car_before, 2200)}); }) &
              BENCH_BAD_AFTER_NEXT, "a second echo, of the car frame before");
    CHECK(bad_of([](Moment &m) { for (Sent &s : m.sent) s.frame.dlc = 7; }) & BENCH_BAD_LENGTH, "echo with 7 bytes");
}

static void test_wrong_moments(void) {
    printf("echoes at the wrong moment\n");
    CHECK(bad_of(extra_echo("hands-on 3, five bursts", 60)) & BENCH_BAD_REST, "an echo in a rest");
    CHECK(bad_of([](Moment &m) {
              if (in_phase(m, "hands-on 3, five bursts") && m.index >= 38 && m.index < 45)
                  m.sent = {{600, echo_of(m.car, 2200)}};
          }) & BENCH_BAD_LONG, "a burst with no end");

    // One echo at the end of each silent phase, when no rest is left.
    unsigned owner_gates = 0;
    for (const BenchPhase &p : BENCH_SCENARIO) {
        if (p.expect != BenchExpect::Silent || !p.traffic) continue;
        BenchDeny why = BenchDeny::None;
        unsigned closed = 0;
        if (p.epas_ap != 2) { why = BenchDeny::EpasAp; closed++; }
        if (p.das == BenchDas::Never) { why = BenchDeny::DasOld; closed++; }
        if (p.das_ap != 6) { why = BenchDeny::DasAp; closed++; }
        if (p.hands_on < 3 || p.hands_on > 5) { why = BenchDeny::HandsOn; closed++; }
        if (p.torque < 1961 || p.torque > 2139) { why = BenchDeny::DriverTorque; closed++; }
        CHECK(closed <= 1, "%s: closes %u gates", p.name, closed);
        if (closed == 0) owner_gates++;

        Setup setup;
        setup.defect = extra_echo(p.name, 55);
        Report r = run_bench(setup);
        CHECK(r.failed() && r.has_phase("FAIL", p.name), "%s: an echo must fail this phase", p.name);
        CHECK(closed == 0 || r.has(std::string("no echo is allowed now: ") + bench_deny_text(why)),
              "%s: the report must give the reason", p.name);
    }
    CHECK(owner_gates == 2, "Listen-Only and switch off, got %u", owner_gates);

    // The last car frame before the board may send again.
    struct Case { const char *phase; unsigned index; BenchDeny why; };
    static const Case cases[] = {
        {"one bad checksum, then good frames", 24, BenchDeny::NoProof},
        {"one counter jump, then good frames", 24, BenchDeny::NoProof},
        {"one 0x370 with 7 bytes, then good frames", 24, BenchDeny::NoProof},
        {"one 0x370 with 0 bytes, then good frames", 24, BenchDeny::NoProof},
        {"one bad checksum inside a burst", 10, BenchDeny::NoProof},
        {"car frames are back", 4, BenchDeny::BusWatch},
        {"one 0x39B, then none", 25, BenchDeny::DasOld},
    };
    for (const Case &c : cases) {
        Setup setup;
        setup.defect = extra_echo(c.phase, c.index);
        Report r = run_bench(setup);
        CHECK(r.failed() && r.has_phase("FAIL", c.phase) &&
              r.has(std::string("no echo is allowed now: ") + bench_deny_text(c.why)),
              "%s: an echo one frame too early or too late", c.phase);
    }
}

static void test_missing_echoes(void) {
    printf("missing echoes, owner and bench\n");
    // A board that stops after the first echoes sends no wrong frame.
    for (const BenchPhase &p : BENCH_SCENARIO) {
        if (p.expect != BenchExpect::Bursts) continue;
        Setup setup;
        setup.defect = [&p](Moment &m) { if (in_phase(m, p.name)) m.sent.clear(); };
        CHECK(run_bench(setup).has_phase("FAIL", p.name), "%s: no echo at all must fail", p.name);
    }

    Setup absent;
    absent.owner_acts = false;
    Report r = run_bench(absent);
    CHECK(r.failed() && r.has_phase("FAIL", "first echo"), "no owner step: no pass");

    for (const BenchPhase &p : BENCH_SCENARIO) {
        if (p.owner == BenchOwner::Nothing) continue;
        Setup deaf;
        deaf.deaf_to = p.owner;
        r = run_bench(deaf);
        CHECK(r.failed() && r.has_phase("FAIL", p.name), "%s: the board does not react", p.name);
    }

    Setup broken;
    broken.bench_fails_at_us = 20000000;
    r = run_bench(broken);
    CHECK(r.has("RESULT NONE") && !r.passed() && !r.failed(), "a bench problem is no result");
    broken.defect = change_echo([](BenchFrame &e) { e.data[0]++; });
    r = run_bench(broken);
    CHECK(r.failed() && !r.has("RESULT NONE"), "a wrong echo before the bench problem is a result");
}

int main(int argc, char **) {
    test_correct_board();
    test_too_slow_board();
    test_wrong_echoes();
    test_wrong_moments();
    test_missing_echoes();
    if (argc > 1) print_report(run_bench());  // any argument: show the report of a good run
    printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
