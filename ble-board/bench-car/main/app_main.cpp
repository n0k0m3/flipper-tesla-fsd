/*
 * app_main.cpp — the bench car on a LilyGO T-2CAN, CAN B terminal (TWAI).
 * The scenario and the checks are in bench_car.h. This file sends the car
 * frames on time, receives, and prints the report on the USB console.
 *
 * Tasks:
 *   bench  owns BenchRun: one time slot every BENCH_SLOT_MS, and the received
 *          frames between the slots
 *   print  writes the report lines. The console can block, the bench task must not
 */

#include <atomic>

#include "driver/gpio.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "esp_twai.h"
#include "esp_twai_onchip.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#include "bench_car.h"

// LilyGO T-2CAN, the same pins as ble-board/main/scrl_board.h.
#define PIN_CAN_TX GPIO_NUM_7
#define PIN_CAN_RX GPIO_NUM_6
#define PIN_MCP2515_RESET GPIO_NUM_9  // low: the controller of CAN A stays off
#define PIN_MCP2515_CS GPIO_NUM_10

#define SLOT_US (BENCH_SLOT_MS * 1000)
// A car frame that goes out later than this can fail a correct board.
#define SLOT_LATE_US 5000

struct Received {
    int64_t at_us;
    BenchFrame frame;
};
struct Line {
    char text[256];
};

static QueueHandle_t s_received;
static QueueHandle_t s_lines;
static twai_node_handle_t s_node;

// The driver keeps the pointer until the frame is on the bus.
static twai_frame_t s_tx;
static uint8_t s_tx_data[8];
static std::atomic<bool> s_tx_busy;

static std::atomic<bool> s_received_lost;
static std::atomic<bool> s_bus_off;
static std::atomic<uint32_t> s_bus_errors;
static std::atomic<uint32_t> s_lines_lost;

static bool on_rx_done(twai_node_handle_t node, const twai_rx_done_event_data_t *, void *) {
    Received r = {};
    twai_frame_t rx = {};
    rx.buffer = r.frame.data;
    rx.buffer_len = sizeof(r.frame.data);
    if (twai_node_receive_from_isr(node, &rx) != ESP_OK) return false;
    r.at_us = esp_timer_get_time();
    r.frame.id = rx.header.id;
    r.frame.dlc = (uint8_t)rx.header.dlc;
    r.frame.standard = !rx.header.ide && !rx.header.rtr;
    BaseType_t woken = pdFALSE;
    if (xQueueSendFromISR(s_received, &r, &woken) != pdTRUE) s_received_lost.store(true);
    return woken == pdTRUE;
}

static bool on_tx_done(twai_node_handle_t, const twai_tx_done_event_data_t *, void *) {
    s_tx_busy.store(false);
    return false;
}

static bool on_state_change(twai_node_handle_t, const twai_state_change_event_data_t *change, void *) {
    if (change->new_sta == TWAI_ERROR_BUS_OFF) s_bus_off.store(true);
    return false;
}

static bool on_error(twai_node_handle_t, const twai_error_event_data_t *, void *) {
    s_bus_errors.fetch_add(1);
    return false;
}

static void print_line(const char *text) {
    Line line;
    strlcpy(line.text, text, sizeof(line.text));
    if (xQueueSend(s_lines, &line, 0) != pdTRUE) s_lines_lost.fetch_add(1);
}

static void print_task(void *) {
    static Line line;
    for (;;) {
        if (xQueueReceive(s_lines, &line, portMAX_DELAY) != pdTRUE) continue;
        puts(line.text);
        uint32_t lost = s_lines_lost.exchange(0);
        if (lost) printf("       (%u lines lost: the console was too slow)\n", (unsigned)lost);
    }
}

static void drive_pin(gpio_num_t pin, int level) {
    gpio_reset_pin(pin);
    gpio_set_level(pin, level);
    gpio_set_direction(pin, GPIO_MODE_OUTPUT);
}

static void start_can(void) {
    drive_pin(PIN_MCP2515_RESET, 0);
    drive_pin(PIN_MCP2515_CS, 1);

    twai_onchip_node_config_t cfg = {};
    cfg.io_cfg.tx = PIN_CAN_TX;
    cfg.io_cfg.rx = PIN_CAN_RX;
    cfg.io_cfg.quanta_clk_out = GPIO_NUM_NC;
    cfg.io_cfg.bus_off_indicator = GPIO_NUM_NC;
    cfg.bit_timing.bitrate = 500000;
    cfg.tx_queue_depth = 1;
    // Each car frame must reach the board exactly once. The board under test
    // sends no ACK in Listen-Only. A normal sender then repeats its frame
    // without end, and the board sees the same counter again and again.
    // Self-test mode is normal mode, but a missing ACK is no error. This node
    // still sends the ACK for the echoes.
    cfg.flags.enable_self_test = 1;
    // Repeat after a real bus error or a lost arbitration. The board did not
    // get that frame, and single shot (0) would make a gap in the counter.
    cfg.fail_retry_cnt = -1;
    ESP_ERROR_CHECK(twai_new_node_onchip(&cfg, &s_node));

    // The timing of the BLE board on this chip (scrl_can_twai.cpp): 80 MHz / 8,
    // 20 quanta, sample point 80 %, SJW 3.
    twai_timing_advanced_config_t timing = {};
    timing.brp = 8;
    timing.tseg_1 = 15;
    timing.tseg_2 = 4;
    timing.sjw = 3;
    ESP_ERROR_CHECK(twai_node_reconfig_timing(s_node, &timing, nullptr));

    twai_event_callbacks_t cbs = {};
    cbs.on_rx_done = on_rx_done;
    cbs.on_tx_done = on_tx_done;
    cbs.on_state_change = on_state_change;
    cbs.on_error = on_error;
    ESP_ERROR_CHECK(twai_node_register_event_callbacks(s_node, &cbs, nullptr));
    ESP_ERROR_CHECK(twai_node_enable(s_node));
}

static bool send(const BenchFrame &f) {
    s_tx = {};
    s_tx.header.id = f.id;
    s_tx.header.dlc = f.dlc;
    memcpy(s_tx_data, f.data, sizeof(s_tx_data));
    s_tx.buffer = s_tx_data;
    s_tx.buffer_len = f.dlc;
    s_tx_busy.store(true);
    return twai_node_transmit(s_node, &s_tx, 0) == ESP_OK;
}

// A problem of the bench itself, or nullptr.
static const char *bench_problem(int64_t late_us) {
    if (s_bus_off.load()) return "bus-off. Check H, L, ground and the termination";
    if (s_tx_busy.load()) return "a car frame did not get on the bus in 20 ms. Check H, L, ground and the termination";
    if (s_received_lost.load()) return "received frames got lost";
    if (late_us > SLOT_LATE_US) return "a car frame was late";
    return nullptr;
}

static void bench_task(void *) {
    static BenchRun run(print_line);
    run.begin();
    int64_t next_slot = esp_timer_get_time() + SLOT_US;
    while (!run.done) {
        int64_t wait_us = next_slot - esp_timer_get_time();
        Received r;
        // The received frames first: they belong to the car frames sent so far.
        if (xQueueReceive(s_received, &r, wait_us > 0 ? pdMS_TO_TICKS((wait_us + 999) / 1000) : 0) == pdTRUE) {
            run.received(r.at_us, r.frame);
            continue;
        }
        int64_t now = esp_timer_get_time();
        if (now < next_slot) continue;
        const char *problem = bench_problem(now - next_slot);
        if (problem) run.bench_failed(problem);
        BenchFrame f;
        if (run.step(now, &f) && !send(f)) run.bench_failed("the CAN driver refused a car frame");
        next_slot += SLOT_US;
    }
    char text[64];
    snprintf(text, sizeof(text), "INFO   Bus errors in this run: %u.", (unsigned)s_bus_errors.load());
    print_line(text);
    vTaskDelete(nullptr);
}

extern "C" void app_main(void) {
    s_received = xQueueCreate(64, sizeof(Received));
    s_lines = xQueueCreate(64, sizeof(Line));
    configASSERT(s_received && s_lines);
    xTaskCreate(print_task, "print", 4096, nullptr, 1, nullptr);
    start_can();
    xTaskCreate(bench_task, "bench", 8192, nullptr, configMAX_PRIORITIES - 3, nullptr);
}
