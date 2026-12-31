/*
 * scrl_ble.cpp — see scrl_ble.h.
 *
 * The NimBLE host task runs the GAP and GATT callbacks. The housekeeping task
 * runs scrl_ble_tick(). The few values that both touch are atomic.
 */

#include "scrl_ble.h"

#include <atomic>
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_bt.h"
#include "esp_debug_helpers.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "nvs.h"
#include "host/ble_hs.h"
#include "host/ble_store.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

#include "scrl_app.h"
#include "scrl_board.h"
#include "scrl_can.h"
#include "scrl_capture.h"
#include "scrl_central.h"
#include "scrl_logbuf.h"
#include "scrl_log.h"
#include "scrl_ota.h"
#include "scrl_passkey.h"
#include "scrl_proc.h"
#include "scrl_settings.h"
#include "scrl_status.h"
#include "scrl_tsl6.h"

extern "C" void ble_store_config_init(void);

static const char *TAG = "scrl_ble";

// e591xxxx-51ba-4d0b-8422-5cb9dc778552, least significant byte first.
#define SCRL_UUID(n)                                                                       \
    BLE_UUID128_INIT(0x52, 0x85, 0x77, 0xdc, 0xb9, 0x5c, 0x22, 0x84, 0x0b, 0x4d, 0xba, 0x51, \
                     (n), 0x00, 0x91, 0xe5)

static const ble_uuid128_t UUID_SERVICE = SCRL_UUID(0x01);
static const ble_uuid128_t UUID_INFO = SCRL_UUID(0x02);
static const ble_uuid128_t UUID_STATUS = SCRL_UUID(0x03);
static const ble_uuid128_t UUID_LIVE = SCRL_UUID(0x04);
static const ble_uuid128_t UUID_SETTINGS = SCRL_UUID(0x05);
static const ble_uuid128_t UUID_COMMAND = SCRL_UUID(0x06);
static const ble_uuid128_t UUID_LOG = SCRL_UUID(0x07);
static const ble_uuid128_t UUID_OTA_CTRL = SCRL_UUID(0x08);
static const ble_uuid128_t UUID_OTA_DATA = SCRL_UUID(0x09);
static const ble_uuid128_t UUID_CAPTURE = SCRL_UUID(0x0A);
static const ble_uuid128_t UUID_TSL6 = SCRL_UUID(0x0B);

enum ChrId : intptr_t {
    CHR_INFO, CHR_STATUS, CHR_LIVE, CHR_SETTINGS, CHR_COMMAND, CHR_LOG, CHR_OTA_CTRL, CHR_OTA_DATA,
    CHR_CAPTURE, CHR_TSL6
};

// Advertise once per second (unit 0.625 ms).
#define ADV_INTERVAL_UNITS 1600
// Log lines sent per tick, so a replay of the ring does not flood the link.
#define LOG_LINES_PER_TICK 4
// Longest value that a write may carry (ATT limit).
#define WRITE_MAX 512

#define READ_AUTH (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_READ_AUTHEN)
#define WRITE_AUTH_FLAGS (BLE_GATT_CHR_F_WRITE_ENC | BLE_GATT_CHR_F_WRITE_AUTHEN)
#define NOTIFY_AUTH \
    (BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_NOTIFY_INDICATE_ENC | BLE_GATT_CHR_F_NOTIFY_INDICATE_AUTHEN)

static uint16_t s_h_info, s_h_status, s_h_live, s_h_settings, s_h_command, s_h_log, s_h_ota_ctrl,
    s_h_ota_data, s_h_capture, s_h_tsl6;

static uint32_t s_passkey;
static uint8_t s_own_addr_type;
static char s_name[12];

static std::atomic<uint16_t> s_conn{BLE_HS_CONN_HANDLE_NONE};
static std::atomic<bool> s_authenticated;
static std::atomic<uint32_t> s_conn_ms;
static std::atomic<bool> s_sub_live, s_sub_log, s_sub_ota, s_sub_capture, s_sub_tsl6;
static std::atomic<bool> s_ready;  // advertising started at least once: a phone can reach the board
static std::atomic<uint32_t> s_pair_until_ms;  // the pairing window closes at this time
static std::atomic<bool> s_pair_open;

static uint32_t s_log_cursor;    // next log line to notify (housekeeping task)
static uint32_t s_live_last_ms;

// Status JSON of the last read at offset 0. A long read takes several requests
// and every one must see the same text.
static char s_status_json[SCRL_STATUS_JSON_MAX + 1u];
static size_t s_status_len;

static void advertise(void);
static uint16_t s_conn_tsl6 = BLE_HS_CONN_HANDLE_NONE;  // NimBLE host task only

// Notifications of one TSL6 frame need this many free msys buffers above the
// reserve, so Status, Live, Log and an update always find buffers.
#define TSL6_MSYS_RESERVE 8

bool scrl_ble_tsl6_send(uint16_t conn, const uint8_t *frame, size_t len) {
    if (conn != s_conn.load() || !s_authenticated.load() || !s_sub_tsl6.load()) return false;
    uint16_t mtu = ble_att_mtu(conn);
    if (mtu < 23u || len == 0u) return false;
    size_t chunk = mtu - 3u;
    size_t parts = (len + chunk - 1u) / chunk;
    if ((size_t)os_msys_num_free() < parts + TSL6_MSYS_RESERVE) return false;
    for (size_t off = 0; off < len; off += chunk) {
        size_t n = len - off < chunk ? len - off : chunk;
        struct os_mbuf *om = ble_hs_mbuf_from_flat(frame + off, (uint16_t)n);
        // The stack frees om, also on an error. A cut frame: the app parser
        // waits for the next 55 7F, as on a TSL6.
        if (!om || ble_gatts_notify_custom(conn, s_h_tsl6, om) != 0) return false;
    }
    return true;
}

// ── helpers ───────────────────────────────────────────────────────────────────

bool scrl_ble_pairing_open(void) {
    if (!s_pair_open.load()) return false;
    if ((int32_t)(scrl_millis() - s_pair_until_ms.load()) >= 0) {
        s_pair_open.store(false);
        return false;
    }
    return true;
}

bool scrl_ble_connected(void) {
    return s_conn.load() != BLE_HS_CONN_HANDLE_NONE;
}

void scrl_ble_open_pairing(uint32_t duration_ms) {
    s_pair_until_ms.store(scrl_millis() + duration_ms);
    s_pair_open.store(true);
}

static bool link_authenticated(uint16_t conn) {
    struct ble_gap_conn_desc desc;
    if (conn == BLE_HS_CONN_HANDLE_NONE || ble_gap_conn_find(conn, &desc) != 0) return false;
    return desc.sec_state.encrypted && desc.sec_state.authenticated;
}

// Send one notification, cut to what the MTU carries. Only on an authenticated link.
static void notify(uint16_t handle, const void *data, size_t len) {
    uint16_t conn = s_conn.load();
    if (conn == BLE_HS_CONN_HANDLE_NONE || !s_authenticated.load()) return;
    uint16_t mtu = ble_att_mtu(conn);
    if (mtu < 23u) return;
    if (len > (size_t)(mtu - 3u)) len = mtu - 3u;
    struct os_mbuf *om = ble_hs_mbuf_from_flat(data, (uint16_t)len);
    if (om) ble_gatts_notify_custom(conn, handle, om);
}

void scrl_ble_forget_bonds(void) {
    ble_store_clear();
    uint16_t conn = s_conn.load();
    if (conn != BLE_HS_CONN_HANDLE_NONE) ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
    scrl_log("BLE  bonds deleted");
}

// ── GATT ──────────────────────────────────────────────────────────────────────

static int read_info(struct os_mbuf *om) {
    const esp_app_desc_t *app = esp_app_get_description();
    const ScrlBootInfo *boot = scrl_app_boot_info();
    uint8_t mac[6] = {};
    esp_read_mac(mac, ESP_MAC_BT);
    char sha[9];
    esp_app_get_elf_sha256(sha, sizeof(sha));
    char json[384];
    int n = snprintf(json, sizeof(json),
                     "{\"fw\":\"%s\",\"build\":\"%s\",\"built\":\"%s %s\",\"idf\":\"%s\","
                     "\"board\":\"%s\",\"chip\":\"%s\",\"can\":\"%s\","
                     "\"id\":\"%02x%02x%02x%02x%02x%02x\",\"rst_log\":[%u,%u,%u,%u],"
                     "\"imax\":%u,\"otaw\":1,\"tmodes\":%u}",
                     app->version, sha, app->date, app->time, app->idf_ver,
                     CONFIG_SCRL_BOARD_ID, CONFIG_IDF_TARGET, SCRL_CAN_KIND,
                     mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
                     (unsigned)boot->reset_log[0], (unsigned)boot->reset_log[1],
                     (unsigned)boot->reset_log[2], (unsigned)boot->reset_log[3],
                     (unsigned)SCROLL_ACK_INTERVAL_MAX_MS, (unsigned)SCRL_SETTINGS_TORQUE_MAX);
    if (n <= 0 || (size_t)n >= sizeof(json)) return BLE_ATT_ERR_UNLIKELY;
    return os_mbuf_append(om, json, (uint16_t)n) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int read_status(struct os_mbuf *om, uint16_t offset) {
    if (offset == 0u || s_status_len == 0u) {
        ScrlStatus st;
        scrl_app_collect_status(&st);
        s_status_len = scrl_status_json(st, s_status_json, sizeof(s_status_json));
        if (s_status_len == 0u) return BLE_ATT_ERR_UNLIKELY;
    }
    return os_mbuf_append(om, s_status_json, (uint16_t)s_status_len) == 0
               ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int read_live(struct os_mbuf *om) {
    ScrlStatus st;
    scrl_app_collect_status(&st);
    uint8_t rec[SCRL_LIVE_RECORD_LEN];
    scrl_live_pack(st, rec);
    return os_mbuf_append(om, rec, sizeof(rec)) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int read_settings(struct os_mbuf *om) {
    static char json[SCRL_SETTINGS_JSON_MAX];  // NimBLE host task only
    size_t n = scrl_settings_to_json(scrl_proc_get_settings(), json, sizeof(json));
    if (n == 0u) return BLE_ATT_ERR_UNLIKELY;
    return os_mbuf_append(om, json, (uint16_t)n) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int write_settings(const uint8_t *data, size_t len) {
    ScrlSettings s = scrl_proc_get_settings();
    bool op_mode_named = false;
    ScrlSettingsParse result =
        scrl_settings_from_json((const char *)data, len, &s, &op_mode_named);
    if (result != ScrlSettingsParse::Ok) {
        scrl_log("SET  write refused, error %u", (unsigned)result);
        return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    }
    scrl_app_apply_settings(s, op_mode_named);
    scrl_log("SET  on=%u mode=%u pat=%u dly=%u gap=%u int=%u op=%u", (unsigned)s.enabled,
             (unsigned)s.mode, (unsigned)s.pattern, (unsigned)s.delay_ms, (unsigned)s.gap_ms,
             (unsigned)s.interval_ms, (unsigned)s.op_mode);
    return 0;
}

static int write_command(const uint8_t *data, size_t len) {
    if (len < 1u) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    if (data[0] == SCRL_CMD_SET_PASSKEY) {
        uint32_t passkey = 0;
        if (!scrl_passkey_from_digits(&data[1], len - 1u, &passkey)) {
            return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
        }
        // Save first. If the save fails, the old passkey stays in use, so the
        // board and its label cannot differ after the next start.
        if (!scrl_app_set_passkey(passkey)) return BLE_ATT_ERR_UNLIKELY;
        s_passkey = passkey;  // for the next pairing; the bonds do not change
        scrl_log("CMD  passkey changed");  // never the digits: the log goes out over BLE
        return 0;
    }
    if (data[0] == SCRL_CMD_CAPTURE_START) {
        if (len < 2u) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        if (!s_sub_capture.load()) return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
        ScrlCapRefuse why = scrl_capture_request_start(data[1], &data[2], len - 2u);
        if (why != ScrlCapRefuse::None) {
            scrl_log("CAP  start refused, reason %u", (unsigned)why);
            return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
        }
        return 0;
    }
    if (data[0] == SCRL_CMD_CAPTURE_MARK) {
        if (len != 2u) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        return scrl_capture_mark(data[1]) ? 0 : BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    }
    if (len != 1u) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    switch (data[0]) {
    case SCRL_CMD_RESET_COUNTERS:
        scrl_app_reset_counters();
        scrl_log("CMD  counters reset");
        return 0;
    case SCRL_CMD_REBOOT:
        scrl_log("CMD  restart");
        scrl_app_request_reboot(500);
        return 0;
    case SCRL_CMD_FORGET_BONDS:
        scrl_ble_forget_bonds();
        return 0;
    case SCRL_CMD_FACTORY_RESET:
        scrl_log("CMD  factory reset");
        scrl_app_factory_reset();
        return 0;
    case SCRL_CMD_CAPTURE_STOP:
        scrl_capture_request_stop();
        return 0;
    case SCRL_CMD_CONFIRM_IMAGE:
        // This write arrived on an authenticated link: BLE, pairing and the
        // path for the next update all work in the new image.
        return scrl_ota_confirm() ? 0 : BLE_ATT_ERR_UNLIKELY;
    default:
        return BLE_ATT_ERR_VALUE_NOT_ALLOWED;
    }
}

static const char *const CHR_NAMES[] = {"info", "status", "live", "settings", "command", "log", "ota_ctrl", "ota_data", "capture", "tsl6"};

static int access_read(ChrId id, struct ble_gatt_access_ctxt *ctxt) {
    switch (id) {
    case CHR_INFO: return read_info(ctxt->om);
    case CHR_STATUS: return read_status(ctxt->om, ctxt->offset);
    case CHR_LIVE: return read_live(ctxt->om);
    case CHR_SETTINGS: return read_settings(ctxt->om);
    default: return BLE_ATT_ERR_READ_NOT_PERMITTED;
    }
}

static int access_write(uint16_t conn, ChrId id, struct ble_gatt_access_ctxt *ctxt);

// A GATT read or write that fails gives one line on the USB console (not in
// the BLE log): the phone side of a failed connect does not show what reached
// the board. A good access gives no line: the app reads Status every 5 s.
static int access_cb(uint16_t conn, uint16_t, struct ble_gatt_access_ctxt *ctxt, void *arg) {
    ChrId id = (ChrId)(intptr_t)arg;
    const char *name = (unsigned)id < sizeof(CHR_NAMES) / sizeof(CHR_NAMES[0]) ? CHR_NAMES[id] : "?";
    if (ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        int rc = access_read(id, ctxt);
        if (rc != 0) ESP_LOGW(TAG, "GATT read %s offset %u: rc %d", name, (unsigned)ctxt->offset, rc);
        return rc;
    }
    unsigned len = ctxt->om ? (unsigned)OS_MBUF_PKTLEN(ctxt->om) : 0u;
    int rc = access_write(conn, id, ctxt);
    if (rc != 0) ESP_LOGW(TAG, "GATT write %s, %u bytes: rc %d", name, len, rc);
    return rc;
}

static int access_write(uint16_t conn, ChrId id, struct ble_gatt_access_ctxt *ctxt) {
    if (ctxt->op != BLE_GATT_ACCESS_OP_WRITE_CHR) return BLE_ATT_ERR_UNLIKELY;

    // The stack already checked encryption and authentication from the flags.
    // Check again: a write here can change what the board sends on the car bus.
    if (!link_authenticated(conn)) return BLE_ATT_ERR_INSUFFICIENT_AUTHEN;

    static uint8_t buf[WRITE_MAX];  // host task only
    uint16_t len = 0;
    if (ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &len) != 0) {
        return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    uint8_t event[SCRL_OTA_EVENT_LEN];
    switch (id) {
    case CHR_SETTINGS:
        return write_settings(buf, len);
    case CHR_COMMAND:
        return write_command(buf, len);
    case CHR_OTA_CTRL: {
        bool restart = scrl_ota_control(buf, len, event);
        if (s_sub_ota.load()) notify(s_h_ota_ctrl, event, sizeof(event));
        if (restart) scrl_app_request_reboot(1500);
        return 0;
    }
    case CHR_OTA_DATA:
        if (scrl_ota_data(buf, len, event) && s_sub_ota.load()) {
            notify(s_h_ota_ctrl, event, sizeof(event));
        }
        return 0;
    case CHR_TSL6:
        // The frames go to the engine in the CAN task. A full buffer drops the
        // write; the TSL6 parser then waits for the next 55 7F.
        scrl_tsl6_ble_event(SCRL_TSL6_EV_DATA, conn, buf, len);
        return 0;
    default:
        return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    }
}

// Every member is named, in declaration order, so the table has no silent defaults.
#define SCRL_CHR(uuid_, id_, flags_, handle_)                                              \
    {.uuid = &(uuid_).u, .access_cb = access_cb, .arg = (void *)(id_), .descriptors = nullptr, \
     .flags = (flags_), .min_key_size = 16, .val_handle = &(handle_), .cpfd = nullptr}

static const struct ble_gatt_chr_def s_chrs[] = {
    SCRL_CHR(UUID_INFO, CHR_INFO, BLE_GATT_CHR_F_READ, s_h_info),
    SCRL_CHR(UUID_STATUS, CHR_STATUS, READ_AUTH, s_h_status),
    SCRL_CHR(UUID_LIVE, CHR_LIVE, READ_AUTH | NOTIFY_AUTH, s_h_live),
    SCRL_CHR(UUID_SETTINGS, CHR_SETTINGS, READ_AUTH | BLE_GATT_CHR_F_WRITE | WRITE_AUTH_FLAGS,
             s_h_settings),
    SCRL_CHR(UUID_COMMAND, CHR_COMMAND, BLE_GATT_CHR_F_WRITE | WRITE_AUTH_FLAGS, s_h_command),
    SCRL_CHR(UUID_LOG, CHR_LOG, NOTIFY_AUTH, s_h_log),
    SCRL_CHR(UUID_OTA_CTRL, CHR_OTA_CTRL, BLE_GATT_CHR_F_WRITE | WRITE_AUTH_FLAGS | NOTIFY_AUTH,
             s_h_ota_ctrl),
    // Write with response too: Bluefy on iOS delivered none of the writes without
    // response, and then blocked the link. A write with response waits for each
    // chunk, so it is slower but iOS cannot drop it. Info says "otaw":1.
    SCRL_CHR(UUID_OTA_DATA, CHR_OTA_DATA,
             BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE | WRITE_AUTH_FLAGS, s_h_ota_data),
    // At the end: the handles of the older characteristics stay the same.
    SCRL_CHR(UUID_CAPTURE, CHR_CAPTURE, NOTIFY_AUTH, s_h_capture),
    SCRL_CHR(UUID_TSL6, CHR_TSL6,
             BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE | WRITE_AUTH_FLAGS | NOTIFY_AUTH, s_h_tsl6),
    {.uuid = nullptr, .access_cb = nullptr, .arg = nullptr, .descriptors = nullptr, .flags = 0,
     .min_key_size = 0, .val_handle = nullptr, .cpfd = nullptr},
};

static const struct ble_gatt_svc_def s_svcs[] = {
    {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &UUID_SERVICE.u, .includes = nullptr,
     .characteristics = s_chrs},
    {.type = 0, .uuid = nullptr, .includes = nullptr, .characteristics = nullptr},
};

// ── GAP ───────────────────────────────────────────────────────────────────────

static void link_down(void) {
    s_conn.store(BLE_HS_CONN_HANDLE_NONE);
    s_authenticated.store(false);
    s_sub_live.store(false);
    s_sub_log.store(false);
    s_sub_ota.store(false);
    s_sub_capture.store(false);  // the capture task stops the capture
    if (s_sub_tsl6.exchange(false)) scrl_tsl6_ble_event(SCRL_TSL6_EV_CLOSE, s_conn_tsl6, nullptr, 0);
    scrl_ota_link_lost();
}

// Bonds of phones: every bond that does not belong to a BLE remote.
#define SCRL_BLE_PHONE_BONDS 2
static int phone_bonds(void) {
    ble_addr_t peers[MYNEWT_VAL(BLE_STORE_MAX_BONDS)];
    int n = 0;
    if (ble_store_util_bonded_peers(peers, &n, MYNEWT_VAL(BLE_STORE_MAX_BONDS)) != 0) return 0;
    int phones = 0;
    for (int i = 0; i < n; i++)
        if (!scrl_central_is_remote(&peers[i])) phones++;
    return phones;
}

static int gap_event(struct ble_gap_event *event, void *) {
    struct ble_gap_conn_desc desc;

    switch (event->type) {
    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            s_conn.store(event->connect.conn_handle);
            s_conn_ms.store(scrl_millis());
            s_authenticated.store(false);
            scrl_log("BLE  connected");
        } else {
            advertise();
        }
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        scrl_log("BLE  disconnected, reason %d", event->disconnect.reason);
        link_down();
        advertise();
        return 0;

    case BLE_GAP_EVENT_ADV_COMPLETE:
        advertise();
        return 0;

    case BLE_GAP_EVENT_ENC_CHANGE:
        ESP_LOGD(TAG, "GAP encryption change, status %d", event->enc_change.status);
        if (ble_gap_conn_find(event->enc_change.conn_handle, &desc) != 0) return 0;
        if (event->enc_change.status == 0 && desc.sec_state.encrypted &&
            desc.sec_state.authenticated) {
            s_authenticated.store(true);
            scrl_log("BLE  link authenticated%s", desc.sec_state.bonded ? ", bonded" : "");
        } else {
            // Encrypted without the passkey (Just Works), or a failure. Such a
            // link gets nothing. Do not keep its bond either.
            s_authenticated.store(false);
            if (event->enc_change.status == 0) ble_store_util_delete_peer(&desc.peer_id_addr);
            ble_gap_terminate(event->enc_change.conn_handle, BLE_ERR_AUTH_FAIL);
            scrl_log("BLE  link refused: not authenticated (status %d)", event->enc_change.status);
        }
        return 0;

    case BLE_GAP_EVENT_PASSKEY_ACTION:
        // A new pairing. A bonded phone does not come here: it has its key.
        // The store also holds the bonds of the BLE remotes: count the phones.
        if (phone_bonds() >= SCRL_BLE_PHONE_BONDS) {
            ble_gap_terminate(event->passkey.conn_handle, BLE_ERR_AUTH_FAIL);
            scrl_log("BLE  pairing refused: %d phones are bonded (hold the button 5 s to delete them)",
                     SCRL_BLE_PHONE_BONDS);
            return 0;
        }
        if (event->passkey.params.action == BLE_SM_IOACT_DISP && scrl_ble_pairing_open()) {
            struct ble_sm_io io = {};
            io.action = BLE_SM_IOACT_DISP;
            io.passkey = s_passkey;
            ble_sm_inject_io(event->passkey.conn_handle, &io);
            // The owner now types the passkey. Give the full time limit again.
            s_conn_ms.store(scrl_millis());
            scrl_log("BLE  pairing started");
        } else {
            ble_gap_terminate(event->passkey.conn_handle, BLE_ERR_AUTH_FAIL);
            scrl_log("BLE  pairing refused: %s",
                     scrl_ble_pairing_open() ? "method" : "pairing window is closed");
        }
        return 0;

    case BLE_GAP_EVENT_REPEAT_PAIRING:
        // The phone lost its key and pairs again. Allow it only in the window.
        if (!scrl_ble_pairing_open()) return BLE_GAP_REPEAT_PAIRING_IGNORE;
        if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0) {
            ble_store_util_delete_peer(&desc.peer_id_addr);
        }
        return BLE_GAP_REPEAT_PAIRING_RETRY;

    case BLE_GAP_EVENT_MTU:
        ESP_LOGD(TAG, "GAP MTU %u", (unsigned)event->mtu.value);
        return 0;

    case BLE_GAP_EVENT_CONN_UPDATE:
        ESP_LOGD(TAG, "GAP connection update, status %d", event->conn_update.status);
        return 0;

    case BLE_GAP_EVENT_SUBSCRIBE: {
        bool on = event->subscribe.cur_notify != 0;
        ESP_LOGD(TAG, "GAP subscribe handle %u notify %u reason %u", (unsigned)event->subscribe.attr_handle,
                 (unsigned)event->subscribe.cur_notify, (unsigned)event->subscribe.reason);
        if (event->subscribe.attr_handle == s_h_live) {
            s_sub_live.store(on);
        } else if (event->subscribe.attr_handle == s_h_log) {
            s_sub_log.store(on);
        } else if (event->subscribe.attr_handle == s_h_ota_ctrl) {
            s_sub_ota.store(on);
        } else if (event->subscribe.attr_handle == s_h_capture) {
            s_sub_capture.store(on);
        } else if (event->subscribe.attr_handle == s_h_tsl6) {
            // Only an authenticated link opens the TSL6 link (the stack checks it too).
            bool open = on && link_authenticated(event->subscribe.conn_handle);
            if (open && !s_sub_tsl6.exchange(true)) {
                s_conn_tsl6 = event->subscribe.conn_handle;
                scrl_tsl6_ble_event(SCRL_TSL6_EV_OPEN, s_conn_tsl6, nullptr, 0);
            } else if (!open && s_sub_tsl6.exchange(false)) {
                scrl_tsl6_ble_event(SCRL_TSL6_EV_CLOSE, s_conn_tsl6, nullptr, 0);
            }
        }
        return 0;
    }

    default:
        return 0;
    }
}

static void advertise(void) {
    if (s_conn.load() != BLE_HS_CONN_HANDLE_NONE || ble_gap_adv_active()) return;

    // Advertising data: flags and the service UUID. The name goes into the scan
    // response: both do not fit into 31 bytes.
    struct ble_hs_adv_fields fields = {};
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    fields.uuids128 = &UUID_SERVICE;
    fields.num_uuids128 = 1;
    fields.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&fields);

    struct ble_hs_adv_fields rsp = {};
    rsp.name = (const uint8_t *)s_name;
    rsp.name_len = (uint8_t)strlen(s_name);
    rsp.name_is_complete = 1;
    if (rc == 0) rc = ble_gap_adv_rsp_set_fields(&rsp);

    struct ble_gap_adv_params params = {};
    params.conn_mode = BLE_GAP_CONN_MODE_UND;
    params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    params.itvl_min = ADV_INTERVAL_UNITS;
    params.itvl_max = ADV_INTERVAL_UNITS;
    if (rc == 0) {
        rc = ble_gap_adv_start(s_own_addr_type, nullptr, BLE_HS_FOREVER, &params, gap_event,
                               nullptr);
    }
    if (rc != 0) ESP_LOGE(TAG, "advertising failed: rc=%d", rc);
    else s_ready.store(true);
}

// A bond or a subscription record did not fit into the store. The stock
// handler deletes the oldest bond to make room. Never do that: a stranger could
// push the owner's phones out that way. The write fails, and the owner deletes
// bonds on purpose (button or command).
static int store_status(struct ble_store_status_event *event, void *arg) {
    if (event->event_code == BLE_STORE_EVENT_OVERFLOW) {
        scrl_log("BLE  bond store is full - nothing deleted, record not kept");
        return BLE_HS_ESTORE_CAP;
    }
    return ble_store_util_status_rr(event, arg);
}

// Layout of the GATT table. Change it with each new or moved characteristic.
// A phone that bonded under another layout keeps its cached table, so the
// board then sends Service Changed (NimBLE keeps it for a bonded phone that
// is not connected, and sends it at the next connection).
// 2 = Capture added (0.4.0)
// 3 = OTA data takes write with response (0.4.2) and TSL6 added (0.6.0).
//     Both came without a new number, so phones bonded before them kept
//     the old table (no 000B: the app showed no car buttons).
#define SCRL_GATT_LAYOUT 3u

static void gatt_layout_check(void) {
    nvs_handle_t h;
    if (nvs_open("scrl", NVS_READWRITE, &h) != ESP_OK) return;
    uint8_t saved = 0;
    if (nvs_get_u8(h, "gattLayout", &saved) != ESP_OK || saved != SCRL_GATT_LAYOUT) {
        ble_svc_gatt_changed(0x0001, 0xFFFF);
        if (nvs_set_u8(h, "gattLayout", SCRL_GATT_LAYOUT) == ESP_OK) nvs_commit(h);
        scrl_log("BLE  GATT table changed: Service Changed sent to the bonded phones");
    }
    nvs_close(h);
}

static void on_sync(void) {
    int rc = ble_hs_util_ensure_addr(0);
    if (rc == 0) rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc == 0) scrl_central_set_own_addr_type(s_own_addr_type);
    if (rc != 0) {
        ESP_LOGE(TAG, "no BLE address: rc=%d", rc);
        return;
    }
    uint8_t addr[6] = {};
    ble_hs_id_copy_addr(s_own_addr_type, addr, nullptr);
    snprintf(s_name, sizeof(s_name), "SCRL-%02X%02X", addr[1], addr[0]);
    ble_svc_gap_device_name_set(s_name);

    // 0 dBm keeps the TX current peak low. The phone is about 1 m away. The TSL6
    // setting "BLE signal strength" (BLEPWR, A3 byte 31 bits 1:0 = engine settings
    // byte 7) lowers it: 0 strong (0 dBm), 1 medium (-6 dBm), 2 weak (-12 dBm). It
    // counts from the next start, as on a TSL6.
    uint8_t blepwr = scrl_proc_get_settings().tsl6[7] & 3u;
    esp_power_level_t level = blepwr == 1 ? ESP_PWR_LVL_N6 : blepwr == 2 ? ESP_PWR_LVL_N12 : ESP_PWR_LVL_N0;
    esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_DEFAULT, level);
    esp_ble_tx_power_set(ESP_BLE_PWR_TYPE_ADV, level);

    // A board with no bond is of no use to its owner: let the first phone pair
    // after any kind of start.
    int bonds = 0;
    if (ble_store_util_count(BLE_STORE_OBJ_TYPE_OUR_SEC, &bonds) == 0 && bonds == 0) {
        scrl_ble_open_pairing(SCRL_BLE_PAIR_WINDOW_BOOT_MS);
    }
    scrl_log("BLE  ready, name %s, %d bond(s), pairing window %s", s_name, bonds,
             scrl_ble_pairing_open() ? "open" : "closed");
    if (bonds > 0) gatt_layout_check();
    advertise();
}

static void on_reset(int reason) {
    ESP_LOGW(TAG, "BLE host reset, reason %d", reason);
    link_down();
}

static void host_task(void *) {
    nimble_port_run();
    nimble_port_freertos_deinit();
}

// ── capture sender ────────────────────────────────────────────────────────────

#define CAPTURE_TASK_STACK    4096
#define CAPTURE_TASK_PRIORITY 4
#define CAPTURE_PERIOD_MS     10u
// Packets per period. Each one also needs a free msys buffer above the
// reserve, so Status, Live, Log and an update always find buffers.
#define CAPTURE_PACKETS_MAX   8
#define CAPTURE_MSYS_RESERVE  12

static void capture_task(void *) {
    static uint8_t pkt[WRITE_MAX];
    for (;;) {
        if (!scrl_capture_active()) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }
        uint16_t conn = s_conn.load();
        if (conn == BLE_HS_CONN_HANDLE_NONE || !s_authenticated.load() || !s_sub_capture.load()) {
            scrl_capture_link_lost();
            vTaskDelay(pdMS_TO_TICKS(CAPTURE_PERIOD_MS));
            continue;
        }
        uint16_t mtu = ble_att_mtu(conn);
        size_t size = mtu > 3u ? (size_t)(mtu - 3u) : 0u;
        if (size > sizeof(pkt)) size = sizeof(pkt);
        ScrlCanInfo can;
        scrl_can_get_info(&can);
        for (int i = 0; i < CAPTURE_PACKETS_MAX; i++) {
            if (os_msys_num_free() < CAPTURE_MSYS_RESERVE) break;
            size_t len = scrl_capture_next_packet(pkt, size, scrl_millis(), can.rx_dropped);
            if (len == 0u) break;
            struct os_mbuf *om = ble_hs_mbuf_from_flat(pkt, (uint16_t)len);
            if (!om) break;
            // The stack frees om, also on an error. The packet comes again.
            if (ble_gatts_notify_custom(conn, s_h_capture, om) != 0) break;
            scrl_capture_sent();
        }
        vTaskDelay(pdMS_TO_TICKS(CAPTURE_PERIOD_MS));
    }
}

void scrl_ble_init(uint32_t passkey, bool power_on) {
    s_passkey = passkey;
    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "NimBLE start failed: %s. The board runs without BLE", esp_err_to_name(err));
        return;
    }
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.store_status_cb = store_status;

    // LE Secure Connections with a passkey (MITM protection) and bonding.
    // Level 4 refuses a pairing request without the SC or the MITM flag.
    ble_hs_cfg.sm_io_cap = BLE_HS_IO_DISPLAY_ONLY;
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_mitm = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_sc_only = 1;
    ble_hs_cfg.sm_sec_lvl = 4;
    ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;

    ble_svc_gap_init();
    ble_svc_gatt_init();
    int rc = ble_gatts_count_cfg(s_svcs);
    if (rc == 0) rc = ble_gatts_add_svcs(s_svcs);
    if (rc != 0) {
        ESP_LOGE(TAG, "GATT table failed: rc=%d", rc);
        return;
    }
    ble_store_config_init();
    if (power_on) scrl_ble_open_pairing(SCRL_BLE_PAIR_WINDOW_BOOT_MS);
    nimble_port_freertos_init(host_task);
    xTaskCreate(capture_task, "capture", CAPTURE_TASK_STACK, nullptr, CAPTURE_TASK_PRIORITY, nullptr);
}

// Host heartbeat (USB console only). While a phone is connected, the
// housekeeping task puts one event on the NimBLE host queue every 5 s. The
// host task runs it and logs nothing, except after a stall. If the event
// still waits at the next beat, the housekeeping task says so: then the fault
// is in the host task, not on the air.
#define HOST_BEAT_MS 5000u
static struct ble_npl_event s_beat_ev;
static bool s_beat_init;
static uint32_t s_beat_last_ms;
static uint32_t s_beat_stalls;   // heartbeats in a row that still waited
static bool s_beat_dumped;       // backtraces printed for this stall

static void host_beat(struct ble_npl_event *) {
    struct ble_gap_conn_desc desc;
    bool was_stalled = s_beat_stalls != 0u;
    s_beat_stalls = 0;
    s_beat_dumped = false;
    if (!was_stalled) return;
    uint16_t conn = s_conn.load();
    if (conn == BLE_HS_CONN_HANDLE_NONE || ble_gap_conn_find(conn, &desc) != 0) {
        ESP_LOGW(TAG, "host task runs again, no link");
        return;
    }
    ESP_LOGW(TAG, "host task runs again: link %u, MTU %u, encrypted %u, authenticated %u, bonded %u, key %u",
             (unsigned)conn, (unsigned)ble_att_mtu(conn), (unsigned)desc.sec_state.encrypted,
             (unsigned)desc.sec_state.authenticated, (unsigned)desc.sec_state.bonded,
             (unsigned)desc.sec_state.key_size);
}

static void host_beat_tick(uint32_t now) {
    if (!s_beat_init) {
        ble_npl_event_init(&s_beat_ev, host_beat, nullptr);
        s_beat_init = true;
    }
    if (s_conn.load() == BLE_HS_CONN_HANDLE_NONE) return;
    if ((uint32_t)(now - s_beat_last_ms) < HOST_BEAT_MS) return;
    s_beat_last_ms = now;
    if (ble_npl_event_is_queued(&s_beat_ev)) {
        s_beat_stalls++;
        ESP_LOGW(TAG, "host task did not run the last heartbeat in %u ms", (unsigned)(s_beat_stalls * HOST_BEAT_MS));
        // Two stalls in a row: print where every task is, one time per stall.
        // Decode with: xtensa-esp32s3-elf-addr2line -pfiaC -e scrl-ble-board.elf <addresses>
        if (s_beat_stalls >= 2u && !s_beat_dumped) {
            s_beat_dumped = true;
#if CONFIG_IDF_TARGET_ARCH_XTENSA
            ESP_LOGW(TAG, "backtrace of all tasks:");
            esp_backtrace_print_all_tasks(24);
#else
            // RISC-V (ESP32-H2): the IDF has no all-task backtrace there.
            ESP_LOGW(TAG, "host task stalled; no all-task backtrace on this chip");
#endif
        }
        return;
    }
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_beat_ev);
}

void scrl_ble_tick(void) {
    uint32_t now = scrl_millis();
    host_beat_tick(now);
    // The update time limits run with or without a phone.
    uint8_t event[SCRL_OTA_EVENT_LEN];
    if (scrl_ota_tick(event, s_ready.load()) && s_sub_ota.load()) notify(s_h_ota_ctrl, event, sizeof(event));

    uint16_t conn = s_conn.load();
    if (conn == BLE_HS_CONN_HANDLE_NONE) return;

    if (!s_authenticated.load()) {
        // A link that stays unauthenticated blocks the one connection slot.
        if ((uint32_t)(now - s_conn_ms.load()) > SCRL_BLE_AUTH_TIMEOUT_MS) {
            ble_gap_terminate(conn, BLE_ERR_REM_USER_CONN_TERM);
            s_conn_ms.store(now);  // one terminate per timeout
            scrl_log("BLE  dropped: no authenticated link in 30 s");
        }
        s_log_cursor = scrl_log_oldest_seq();  // the phone gets the whole ring on subscribe
        return;
    }

    if (s_sub_live.load() && (uint32_t)(now - s_live_last_ms) >= 1000u) {
        s_live_last_ms = now;
        ScrlStatus st;
        scrl_app_collect_status(&st);
        uint8_t rec[SCRL_LIVE_RECORD_LEN];
        scrl_live_pack(st, rec);
        notify(s_h_live, rec, sizeof(rec));
    }

    if (s_sub_log.load()) {
        uint32_t oldest = scrl_log_oldest_seq();
        if ((int32_t)(s_log_cursor - oldest) < 0) s_log_cursor = oldest;
        char line[SCRL_LOG_LINE_MAX];
        for (int i = 0; i < LOG_LINES_PER_TICK && scrl_log_read(s_log_cursor, line, sizeof(line)); i++) {
            notify(s_h_log, line, strlen(line));
            s_log_cursor++;
        }
    }
}
