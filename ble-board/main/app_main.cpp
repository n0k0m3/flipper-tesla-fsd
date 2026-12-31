/*
 * app_main.cpp — BLE Scroll Ack board. The board is a build option
 * (Kconfig SCRL_BOARD, pins in scrl_board.h).
 *
 * Tasks:
 *   can           takes frames from the CAN backend, runs the frame logic,
 *                 sends the ticks, runs the TSL6 engine (scrl_tsl6.h), and
 *                 owns the CAN controller
 *   mcp2515/fd    SPI builds only: polls the CAN controller (scrl_can_hw.h)
 *   housekeeping  button, console copy of the event log, BLE notifications,
 *                 update time limits, delayed restart
 *   NimBLE host   BLE callbacks (settings, commands, update data)
 */

#include <atomic>
#include <stdio.h>

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_store.h"

#include "scrl_app.h"
#include "scrl_ble.h"
#include "scrl_board.h"
#include "scrl_capture.h"
#include "scrl_central.h"
#include "scrl_can.h"
#include "scrl_log.h"
#include "scrl_logbuf.h"
#include "scrl_ota.h"
#include "scrl_proc.h"
#include "scrl_spi.h"
#include "scrl_store.h"
#include "scrl_tsl6.h"

static const char *TAG = "scrl";

// Above the NimBLE host task, below the BLE controller task: frame handling
// goes before BLE work, and the radio timing stays intact.
#define CAN_TASK_PRIORITY (configMAX_PRIORITIES - 3)
#define CAN_TASK_STACK 6144  // the TSL6 engine calls nest deeper than the Scroll Ack code
// Longest wait for a frame: the CAN task also checks the bus and the settings.
#define CAN_RX_WAIT_MS 20u
#define CAN_ECHO_WAIT_MS 2u
#define HOUSEKEEPING_PRIORITY 3
#define HOUSEKEEPING_STACK 6144
#define HOUSEKEEPING_PERIOD_MS 100u
// NanoH2 pin probe: listen this long on one Grove pin before the other one gets a turn.
#define PROBE_DWELL_MS 3000u
// A failed controller start is tried again after this long.
#define CAN_RETRY_MS 1000u
// Shortest time between two "bus errors" lines in the event log.
#define BUS_ERROR_LOG_MS 10000u
// The passkey line repeats on the USB console this often, in the first
// PASSKEY_ECHO_BOOT_MS after a boot and while the pairing window is open, but
// not while a phone is connected. A flash page that opens the port after the
// reset (the S3 and H2 USB port drops during a reset) still sees it. USB
// console only, never the BLE log.
#define PASSKEY_ECHO_PERIOD_MS 3000u
#define PASSKEY_ECHO_BOOT_MS (2u * 60u * 1000u)
// Hold the button this long to delete the bonds.
#define BUTTON_LONG_MS 5000u

static ScrlBootInfo s_boot;
static std::atomic<bool> s_reboot_pending;
static std::atomic<uint32_t> s_reboot_at_ms;

// ── functions for the BLE and update code (scrl_app.h) ────────────────────────

void scrl_app_collect_status(ScrlStatus *out) {
    scrl_proc_fill_status(out);
    ScrlCanInfo can;
    scrl_can_get_info(&can);
    out->rx_dropped = can.rx_dropped + can.rx_rejected;
    out->tx_ok = can.tx_ok;
    out->tx_failed = can.tx_failed;
    out->tx_refused = can.tx_refused;
    out->bus_off_count = can.bus_off_count;
    out->rx_pin = can.rx_pin;
    out->reset_reason = s_boot.reset_reason;
    out->power_on_count = s_boot.power_on_count;
    out->uptime_s = scrl_millis() / 1000u;
    if (can.pins_checked) out->flags |= SCRL_FLAG_PINS_CHECKED;
    if (can.running) out->flags |= SCRL_FLAG_CAN_RUNNING;
    if (scrl_ble_pairing_open()) out->flags |= SCRL_FLAG_PAIRING_OPEN;
}

void scrl_app_apply_settings(const ScrlSettings &settings, bool release_bus_off_lock) {
    scrl_proc_set_settings(settings, release_bus_off_lock);
    scrl_store_save_settings(settings);
}

void scrl_app_reset_counters(void) {
    scrl_proc_reset_counters();
}

void scrl_app_request_reboot(uint32_t delay_ms) {
    s_reboot_at_ms.store(scrl_millis() + delay_ms);
    s_reboot_pending.store(true);
}

void scrl_app_factory_reset(void) {
    // Stop sending first: the settings go back to off and Listen-Only.
    scrl_proc_set_settings(scrl_settings_defaults(), false);
    scrl_store_factory_reset();
    scrl_tsl6_erase_store();
    ble_store_clear();
    scrl_app_request_reboot(500);
}

bool scrl_app_set_passkey(uint32_t passkey) {
    if (!scrl_store_set_passkey(passkey)) return false;
    s_boot.passkey = passkey;
    // USB console only, like the line at boot.
    ESP_LOGI(TAG, "BLE passkey changed: %06u", (unsigned)passkey);
    return true;
}

const ScrlBootInfo *scrl_app_boot_info(void) {
    return &s_boot;
}

// ── board ─────────────────────────────────────────────────────────────────────

[[maybe_unused]] static void drive_pin(int pin, int level) {
    gpio_reset_pin((gpio_num_t)pin);
    gpio_set_level((gpio_num_t)pin, level);
    gpio_set_direction((gpio_num_t)pin, GPIO_MODE_OUTPUT);
}

// The fixed outputs of the board (scrl_board.h): LEDs, display and the CAN
// controller that the build does not use.
static void board_pins_init(void) {
#if defined(SCRL_BOOT_LOW_PINS)
    const int low_pins[] = SCRL_BOOT_LOW_PINS;
    for (int pin : low_pins) drive_pin(pin, 0);
#endif
#if defined(SCRL_BOOT_HIGH_PINS)
    const int high_pins[] = SCRL_BOOT_HIGH_PINS;
    for (int pin : high_pins) drive_pin(pin, 1);
#endif
#if defined(SCRL_PIN_IDLE_INPUTS)
    const int idle_pins[] = SCRL_PIN_IDLE_INPUTS;
    for (int pin : idle_pins) {
        gpio_reset_pin((gpio_num_t)pin);
        gpio_set_direction((gpio_num_t)pin, GPIO_MODE_INPUT);
        gpio_set_pull_mode((gpio_num_t)pin, GPIO_PULLUP_ONLY);
    }
#endif
#if defined(SCRL_QUIET_MCP2518FD)
    // T-2CAN FD on can0: the MCP2518FD on can1 is idle. Configuration mode
    // with ABAT takes it off the bus, also when it still runs from before an
    // ESP32 reset (an earlier can1 image). WRITE CiCON byte 3 = 0x0C.
    scrl_spi_init(SCRL_PIN_SPI_SCK, SCRL_PIN_SPI_MISO, SCRL_PIN_SPI_MOSI, SCRL_PIN_SPI_CS, 800000u);
    {
        ScrlSpiLock lock;
        uint8_t req[3] = {0x20, 0x03, 0x0C};
        scrl_spi_transfer(req, sizeof(req));
    }
#endif
    // The button pulls its pin low. On most boards it is also a boot strap
    // pin: input only.
    gpio_reset_pin((gpio_num_t)SCRL_PIN_BUTTON);
    gpio_set_direction((gpio_num_t)SCRL_PIN_BUTTON, GPIO_MODE_INPUT);
    gpio_set_pull_mode((gpio_num_t)SCRL_PIN_BUTTON,
                       SCRL_BUTTON_PULLUP ? GPIO_PULLUP_ONLY : GPIO_FLOATING);
}

// Short press: open the pairing window for 2 minutes. Hold 5 s: delete the bonds too.
static void button_poll(uint32_t now) {
    static bool down;          // debounced state
    static bool long_done;
    static uint8_t same;       // samples in a row that differ from `down`
    static uint32_t down_ms;

    bool pressed = gpio_get_level((gpio_num_t)SCRL_PIN_BUTTON) == 0;
    if (pressed == down) {
        same = 0;
    } else if (++same >= 2u) {  // 2 samples = 200 ms
        same = 0;
        down = pressed;
        if (down) {
            down_ms = now;
            long_done = false;
        } else if (!long_done) {
            scrl_ble_open_pairing(SCRL_BLE_PAIR_WINDOW_BUTTON_MS);
            scrl_log("BTN  pairing window open for 2 min");
        }
    }
    if (down && !long_done && (uint32_t)(now - down_ms) >= BUTTON_LONG_MS) {
        long_done = true;
        scrl_ble_forget_bonds();
        scrl_ble_open_pairing(SCRL_BLE_PAIR_WINDOW_BUTTON_MS);
        scrl_log("BTN  held 5 s: bonds deleted, pairing window open for 2 min");
    }
}

static void housekeeping_task(void *) {
    uint32_t console_cursor = 0;
    uint32_t passkey_echo_ms = scrl_millis();
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(HOUSEKEEPING_PERIOD_MS));
        uint32_t now = scrl_millis();

        button_poll(now);
        scrl_ble_tick();

        // No echo while a phone is connected: it has paired, or types the
        // passkey from the label now.
        if (!scrl_ble_connected() && (now < PASSKEY_ECHO_BOOT_MS || scrl_ble_pairing_open()) &&
            (uint32_t)(now - passkey_echo_ms) >= PASSKEY_ECHO_PERIOD_MS) {
            passkey_echo_ms = now;
            ESP_LOGI(TAG, "BLE passkey: %06u (board %s)", (unsigned)s_boot.passkey, CONFIG_SCRL_BOARD_ID);
        }

        // Copy new event lines to the USB console.
        uint32_t oldest = scrl_log_oldest_seq();
        if ((int32_t)(console_cursor - oldest) < 0) console_cursor = oldest;
        char line[SCRL_LOG_LINE_MAX];
        while (scrl_log_read(console_cursor, line, sizeof(line))) {
            ESP_LOGI(TAG, "%s", line);
            console_cursor++;
        }

        if (s_reboot_pending.load() && (int32_t)(now - s_reboot_at_ms.load()) >= 0) {
            ESP_LOGW(TAG, "restart");
            esp_restart();  // the reset puts the Grove pins back to inputs
        }
    }
}

// The CAN task owns the controller: start, stop, mode change, bus-off, probe.
static void can_task(void *) {
    bool running = false;
    bool listen_only = true;
    uint32_t start_at = 0;        // earliest time for the next start
#if defined(SCRL_CAN_PIN_PROBE)
    uint32_t probe_mark_ms = 0;   // start of the current probe dwell
    uint32_t probe_frames = 0;    // rx count at probe_mark_ms
    int8_t probe_found_pin = -1;  // pin that showed frames, reported once per change
#endif
    uint32_t logged_bus_errors = 0;
    uint32_t bus_error_log_ms = 0;
    int8_t logged_mode = -1;      // mode of the last "started" line: the probe restarts
                                  // the controller every few seconds and must not log each one

    for (;;) {
        uint32_t now = scrl_millis();
        bool want_listen_only = !scrl_proc_active();

        // A start time that stays in the past for 25 days would read as a time
        // in the future (32-bit wrap) and hold the next start.
        if (running) start_at = now;

        // An echo that did not leave the controller in time: stop the
        // controller, which removes it.
        if (running && scrl_can_echo_overdue(now)) {
            scrl_can_stop();
            running = false;
            logged_mode = -1;
            start_at = now + SCRL_CAN_BUS_OFF_REST_MS;
            scrl_proc_note_can_restart();
            scrl_log("TORQ an echo did not leave the board in %u ms - controller restarts",
                     (unsigned)scrl_can_echo_max_ms());
        }

        if ((!running || want_listen_only != listen_only || scrl_can_restart_wanted()) &&
            (int32_t)(now - start_at) >= 0) {
            running = scrl_can_start(want_listen_only);
            listen_only = want_listen_only;
            scrl_proc_note_can_restart();
            if (running) {
                if (logged_mode != (int8_t)listen_only) {
                    logged_mode = (int8_t)listen_only;
                    scrl_log("CAN  started %s", listen_only ? "Listen-Only" : "Active");
                }
#if defined(SCRL_CAN_PIN_PROBE)
                ScrlCanInfo info;
                scrl_can_get_info(&info);
                probe_mark_ms = now;
                probe_frames = info.rx_frames;
#endif
            } else {
                start_at = now + CAN_RETRY_MS;
            }
        }

        scrl_capture_can_tick();
        uint32_t wait_ms = scrl_tsl6_poll();
        if (wait_ms > CAN_RX_WAIT_MS) wait_ms = CAN_RX_WAIT_MS;
        // An echo in the controller: look again soon (scrl_can_echo_overdue above).
        if (scrl_can_echo_pending() && wait_ms > CAN_ECHO_WAIT_MS) wait_ms = CAN_ECHO_WAIT_MS;
        if (wait_ms < portTICK_PERIOD_MS) wait_ms = portTICK_PERIOD_MS;  // never spin: lower tasks must run
        CanFrame frame;
        if (scrl_can_receive(&frame, wait_ms)) {
            scrl_capture_can_feed(frame.id, frame.ext != 0u, frame.dlc, frame.data,
                                  frame.rx_ms ? frame.rx_ms : scrl_millis());
            // The engine runs after the tick block. Tell the tick block first
            // when the engine edits this frame, so both do not copy it.
            scrl_proc_handle_frame(frame, scrl_tsl6_wheel_busy());
            scrl_tsl6_frame(frame);
        }

        ScrlCanEvent event = scrl_can_poll_event();
        if (event != SCRL_CAN_EVENT_NONE) {
            running = false;
            logged_mode = -1;  // log the restart
            start_at = scrl_millis() + SCRL_CAN_BUS_OFF_REST_MS;
            scrl_proc_note_can_restart();
            if (event == SCRL_CAN_EVENT_BUS_OFF_LIMIT) {
                scrl_proc_set_inhibit(SCRL_INHIBIT_BUS_OFF, true);
                scrl_log("CAN  bus-off limit reached - locked to Listen-Only");
            } else {
                scrl_log("CAN  bus-off - controller restarts");
            }
        }

        ScrlCanInfo info;
        scrl_can_get_info(&info);

        // Bus errors are not in the Status JSON (no room). Report a rise here,
        // at most once in 10 s. A steady rise can mean a wrong bit timing.
        if (info.bus_errors != logged_bus_errors &&
            (uint32_t)(now - bus_error_log_ms) >= BUS_ERROR_LOG_MS) {
            scrl_log("CAN  bus errors %u (+%u)", (unsigned)info.bus_errors,
                     (unsigned)(info.bus_errors - logged_bus_errors));
            logged_bus_errors = info.bus_errors;
            bus_error_log_ms = now;
        }

#if defined(SCRL_CAN_PIN_PROBE)
        // NanoH2 pin probe, only in a build with unchecked pins. Both Grove
        // pins are inputs here, so the probe cannot disturb the transceiver.
        if (running && (uint32_t)(now - probe_mark_ms) >= PROBE_DWELL_MS) {
            if (info.rx_frames != probe_frames) {
                if (probe_found_pin != info.rx_pin) {
                    probe_found_pin = info.rx_pin;
                    scrl_log("CAN  frames arrive on GPIO%d: RX = GPIO%d, TX = GPIO%d",
                             (int)info.rx_pin, (int)info.rx_pin,
                             info.rx_pin == SCRL_PIN_GROVE_A ? SCRL_PIN_GROVE_B : SCRL_PIN_GROVE_A);
                }
            } else {
                scrl_can_stop();
                scrl_can_probe_swap_rx();
                running = false;
                start_at = now;
            }
            probe_mark_ms = now;
            probe_frames = info.rx_frames;
        }
#endif
    }
}

extern "C" void app_main(void) {
    board_pins_init();
    scrl_logbuf_init();
    scrl_store_init();
    s_boot = scrl_store_boot();
    ScrlSettings settings = scrl_store_load_settings();
    scrl_central_init();            // the BLE remote list, before BLE and the engine start
    scrl_tsl6_init(settings.tsl6);  // before the CAN task: the engine keeps its own settings

    scrl_can_init();
    ScrlCanInfo can;
    scrl_can_get_info(&can);
    bool can_tx = can.pins_checked;
#if defined(CONFIG_SCRL_NEVER_TX)
    can_tx = false;
#endif
    scrl_proc_init(settings, can_tx ? 0u : SCRL_INHIBIT_NO_TX_PIN);
    scrl_ota_init();  // may hold the board in Listen-Only until the image is confirmed

    scrl_log("BOOT reset reason %u, power-on count %u", (unsigned)s_boot.reset_reason,
             (unsigned)s_boot.power_on_count);
    ESP_LOGI(TAG, "board %s (%s), CAN %s", CONFIG_SCRL_BOARD_ID, SCRL_BOARD_NAME, SCRL_CAN_KIND);
    if (!can.pins_checked) scrl_log("CAN  pins not checked: Listen-Only pin probe");
#if defined(CONFIG_SCRL_NEVER_TX)
    scrl_log("CAN  Listen-Only build: never transmits");
#endif
    // The passkey goes only to the USB console, never into the event log that
    // BLE sends out. Write it on the label of the board.
    ESP_LOGI(TAG, "BLE passkey: %06u (board %s)", (unsigned)s_boot.passkey, CONFIG_SCRL_BOARD_ID);

    // One core for the CAN task: the TWAI node then has its interrupt on that
    // core, so the task never stops a node while its interrupt handler runs on
    // the other core (scrl_can_twai.cpp, wait_for_timer_task).
    xTaskCreatePinnedToCore(can_task, "can", CAN_TASK_STACK, nullptr, CAN_TASK_PRIORITY, nullptr,
                            CONFIG_FREERTOS_NUMBER_OF_CORES - 1);
    // The pairing window of power-on does not open on a restart (command,
    // update, crash): only a real power-on counts.
    scrl_ble_init(s_boot.passkey, s_boot.reset_reason == (uint8_t)ESP_RST_POWERON);
    xTaskCreate(housekeeping_task, "housekeeping", HOUSEKEEPING_STACK, nullptr,
                HOUSEKEEPING_PRIORITY, nullptr);
}
