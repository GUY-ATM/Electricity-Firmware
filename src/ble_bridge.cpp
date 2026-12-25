#include "ble_bridge.h"
#include "fw_log.h"
#include "vbat_monitor.h"
#include "media_store.h"
#include "wp_wifi.h"
#include "media_relay.h"
#include "display_mode.h"
#include "ambient_light.h"
#include "battery_data.h"
#include "liquid_fit.h"

#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLEUtils.h>
#include <BLE2902.h>
#include <Preferences.h>
#include <math.h>

#include <ArduinoJson.h>

static BLEServer *g_server = NULL;
static BLECharacteristic *g_char_data = NULL;
static BLECharacteristic *g_char_cmd = NULL;
static BLECharacteristic *g_char_ack = NULL;
static BLECharacteristic *g_char_wp = NULL;
static BLECharacteristic *g_char_wpstat = NULL;

static bool g_connected = false;

static int  g_link_count = 0;

/* 在主循环恢复广播，避免 BLE 回调加锁死锁。 */

static volatile bool g_adv_resume = false;

/* 并发链路上限须与 NimBLE 配置一致。 */

#define BLE_MAX_LINKS 3

static ble_command_cb_t g_cmd_cb = NULL;
static ble_brightness_cb_t g_bright_cb = NULL;
static ble_color_cb_t g_color_cb = NULL;
static ble_cal_cb_t g_cal_cb = NULL;
static ble_activity_cb_t g_activity_cb = NULL;

static int g_brightness = FW_SCREEN_BRIGHTNESS;

static uint32_t g_poll_interval_ms = BLE_POLL_INTERVAL_DEFAULT_MS;

static int g_amb_bright = AMB_BRIGHT_PCT;

static int16_t g_cal[BLE_CAL_ITEMS] = {1000, 1000, 1000, 1000, 1000, 1000};
static volatile bool g_cal_dirty = false;

static Preferences g_prefs;
static bool g_prefs_ok = false;

#define NVS_NS      "batt_cfg"
#define NVS_POLL    "poll"
#define NVS_BRIGHT  "bright"
#define NVS_AMB     "amb"

#define NVS_AMB_FA  "amb_fa"
#define NVS_AMB_FM  "amb_fm"
#define NVS_AMB_FH  "amb_fh"
#define NVS_AMB_RV  "amb_rv"
#define NVS_BLD     "bld"
#define NVS_FLR     "flr"
#define NVS_ROOM    "room"
#define NVS_CAP     "cap"

#define NVS_WIFI_SSID "wifi_ssid"
#define NVS_WIFI_PASS "wifi_pass"

static int  g_building  = 0;
static int  g_floor     = 0;
static int  g_room      = 0;
static bool g_room_valid = false;

static uint32_t g_color = BLE_COLOR_DEFAULT;

static volatile bool g_sleeping = false;
static uint32_t g_color_staged = BLE_COLOR_DEFAULT;
static int16_t  g_cal_staged[BLE_CAL_ITEMS] = {1000, 1000, 1000, 1000, 1000, 1000};

static volatile bool g_ui_dirty = false;

static ble_battery_t g_last_battery = {0};
static bool g_has_last = false;
static bool g_push_pending = false;
static uint32_t g_last_push_ms = 0;

static uint8_t  s_hello_burst = 0;
static uint32_t s_hello_ms    = 0;

static bool ble_handle_command(const char *action, const char *value, bool has_value,
                               char *msg, size_t msg_len, bool *pending);
static void send_battery_frame(void);
static void send_hello_frame(void);

static bool parse_rgb888(const char *s, uint32_t *out)
{
    if (s == NULL || out == NULL) return false;

    while (*s == ' ' || *s == '\t') s++;
    if (*s == '\0') return false;

    bool is_hex = false;
    if (*s == '#') {
        is_hex = true;
        s++;
    } else if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        is_hex = true;
        s += 2;
    } else if (strlen(s) == 6) {
        is_hex = true;
    }

    char *end = NULL;
    unsigned long v = strtoul(s, &end, is_hex ? 16 : 10);
    if (end == s) return false;
    if (v > 0xFFFFFFUL) return false;

    *out = (uint32_t)v;
    return true;
}

/* 高频 BLE 写回调中不打串口日志。 */

static inline void ble_note_activity(void)
{
    if (g_activity_cb != NULL) {
        g_activity_cb();
    }
}

class CmdCallbacks : public BLECharacteristicCallbacks {
    void onWrite(BLECharacteristic *pCharacteristic) override {
        String value = pCharacteristic->getValue();
        if (value.isEmpty()) return;
        const char *raw = value.c_str();

        ble_note_activity();

        char action[32] = {0};

        char val_str[256] = {0};
        bool has_value = false;

        JsonDocument doc;
        DeserializationError err = deserializeJson(doc, raw);
        if (!err) {
            const char *act = doc["action"] | "";
            strncpy(action, act, sizeof(action) - 1);

            if (doc["param"].is<JsonObject>()) {

                String paramStr;
                serializeJson(doc["param"], paramStr);
                strncpy(val_str, paramStr.c_str(), sizeof(val_str) - 1);
                has_value = true;
            } else if (doc["value"].is<int>()) {
                int v = doc["value"].as<int>();
                snprintf(val_str, sizeof(val_str), "%d", v);
                has_value = true;
            } else if (doc["value"].is<const char *>()) {
                strncpy(val_str, doc["value"], sizeof(val_str) - 1);
                has_value = true;
            }
        } else {

            const char *eq = strchr(raw, '=');
            if (eq) {
                size_t len = eq - raw;
                if (len >= sizeof(action)) len = sizeof(action) - 1;
                memcpy(action, raw, len);
                action[len] = '\0';
                strncpy(val_str, eq + 1, sizeof(val_str) - 1);
                has_value = true;
            } else {
                strncpy(action, raw, sizeof(action) - 1);
            }
        }

        char ack_msg[48] = {0};
        bool pending = false;
        bool ok = ble_handle_command(action, val_str, has_value, ack_msg, sizeof(ack_msg), &pending);

        if (g_cmd_cb) {
            g_cmd_cb(action, has_value ? val_str : "");
        }

        ble_bridge_send_ack(action, ok, ack_msg, pending);
    }
};

class WpCallbacks : public BLECharacteristicCallbacks {
    void onWrite(BLECharacteristic *pCharacteristic) override {
        const uint8_t *p = pCharacteristic->getData();
        size_t n = pCharacteristic->getLength();
        if (p == NULL || n <= 6) return;

        ble_note_activity();

        uint32_t off = (uint32_t)p[2] | ((uint32_t)p[3] << 8) |
                       ((uint32_t)p[4] << 16) | ((uint32_t)p[5] << 24);

        if (!wp_wifi_active()) media_store_upload_chunk(off, p + 6, (uint32_t)(n - 6));
    }
};

static void server_on_connected(uint16_t conn_id)
{
    g_link_count++;
    g_connected = true;
    /* 通知交由主循环处理，不在 BLE 回调中执行。 */
    g_push_pending = true;

    s_hello_burst = 4;
    s_hello_ms    = millis();

    ble_note_activity();
    media_relay_on_connect(conn_id);

    g_adv_resume = true;
    LOGI("[ble] 已连接 conn=%u（在线 %d 条）\n",
         (unsigned)conn_id, g_link_count);

    LOGI("[ble] 本机固件: %s (ed=%s, 数据源=%s)\n",
         FW_EDITION_NAME, FW_EDITION_TAG, FW_EDITION_SOURCE);
}

static void server_on_disconnected(uint16_t conn_id)
{
    if (g_link_count > 0) g_link_count--;
    g_connected = (g_link_count > 0);
    if (!g_connected) {
        g_push_pending = false;
        s_hello_burst  = 0;
    }

    if (!wp_wifi_active() && media_store_upload_active()) {
        media_store_upload_abort("disconnected");
    }
    media_relay_on_disconnect(conn_id);
    LOGI("[ble] 已断开 conn=%u（在线 %d 条）%s\n",
         (unsigned)conn_id, g_link_count,
         g_connected ? "" : "，重新广播");
    if (!g_connected) {

        g_adv_resume = false;
        BLEDevice::startAdvertising();
    }
}

class ServerCallbacks : public BLEServerCallbacks {
    void onConnect(BLEServer *server) override {
        server_on_connected(0xFFFF);
    }
    void onDisconnect(BLEServer *server) override {
        server_on_disconnected(0xFFFF);
    }
#if defined(CONFIG_BLUEDROID_ENABLED)
    void onConnect(BLEServer *server, esp_ble_gatts_cb_param_t *param) override {
        server_on_connected(param ? param->connect.conn_id : 0xFFFF);
    }
    void onDisconnect(BLEServer *server, esp_ble_gatts_cb_param_t *param) override {
        server_on_disconnected(param ? param->disconnect.conn_id : 0xFFFF);
    }
    void onMtuChanged(BLEServer *server, esp_ble_gatts_cb_param_t *param) override {

        LOGV("[ble] MTU 协商 conn=%u mtu=%u（载荷 %u）\n",
             (unsigned)param->mtu.conn_id, (unsigned)param->mtu.mtu,
             (unsigned)(param->mtu.mtu > 3 ? param->mtu.mtu - 3 : 0));
    }
#elif defined(CONFIG_NIMBLE_ENABLED)
    void onConnect(BLEServer *server, ble_gap_conn_desc *desc) override {
        server_on_connected(desc ? desc->conn_handle : 0xFFFF);
    }
    void onDisconnect(BLEServer *server, ble_gap_conn_desc *desc) override {
        server_on_disconnected(desc ? desc->conn_handle : 0xFFFF);
    }
    void onMtuChanged(BLEServer *server, ble_gap_conn_desc *desc, uint16_t mtu) override {
        LOGV("[ble] MTU 协商 conn=%u mtu=%u（载荷 %u）\n",
             (unsigned)(desc ? desc->conn_handle : 0xFFFF), (unsigned)mtu,
             (unsigned)(mtu > 3 ? mtu - 3 : 0));
    }
#endif
};

static uint32_t clamp_poll_interval(uint32_t ms)
{
    if (ms < BLE_POLL_INTERVAL_MIN_MS) return BLE_POLL_INTERVAL_MIN_MS;
    if (ms > BLE_POLL_INTERVAL_MAX_MS) return BLE_POLL_INTERVAL_MAX_MS;
    return ms;
}

static void ble_prefs_load(void)
{
    g_prefs_ok = g_prefs.begin(NVS_NS, false);
    if (!g_prefs_ok) {
        LOGELN("[ble] NVS 不可用，获取间隔/亮度用默认值");
        g_poll_interval_ms = BLE_POLL_INTERVAL_DEFAULT_MS;
        g_brightness = FW_SCREEN_BRIGHTNESS;
        return;
    }

    uint32_t ms = g_prefs.getUInt(NVS_POLL, BLE_POLL_INTERVAL_DEFAULT_MS);
    g_poll_interval_ms = clamp_poll_interval(ms);

    int b = (int)g_prefs.getUChar(NVS_BRIGHT, FW_SCREEN_BRIGHTNESS);
    if (b < 0) b = 0;
    if (b > 100) b = 100;
    g_brightness = b;

    int ab = (int)g_prefs.getUChar(NVS_AMB, AMB_BRIGHT_PCT);
    if (ab < 0) ab = 0;
    if (ab > 100) ab = 100;
    g_amb_bright = ab;
    ambient_light_set_bright(g_amb_bright);

    ambient_light_set_flow_amp((int)g_prefs.getUChar(NVS_AMB_FA, AMB_FLOW_AMP_DEF));
    ambient_light_set_flow_ms((int)g_prefs.getUShort(NVS_AMB_FM, AMB_FLOW_MS_DEF));
    ambient_light_set_hue_deg((int)g_prefs.getUChar(NVS_AMB_FH, AMB_HUE_DEG_DEF));
    ambient_light_set_reverse(g_prefs.getUChar(NVS_AMB_RV, AMB_REVERSE_DEF) != 0);

    if (g_prefs.isKey(NVS_BLD) && g_prefs.isKey(NVS_FLR) && g_prefs.isKey(NVS_ROOM)) {
        int bld = (int)g_prefs.getUInt(NVS_BLD, 0);
        int flr = (int)g_prefs.getUInt(NVS_FLR, 0);
        int rm  = (int)g_prefs.getUInt(NVS_ROOM, 0);
        if (bld >= BLE_ROOM_BUILDING_MIN && bld <= BLE_ROOM_BUILDING_MAX &&
            flr >= BLE_ROOM_FLOOR_MIN    && flr <= BLE_ROOM_FLOOR_MAX &&
            rm  >= BLE_ROOM_NUMBER_MIN   && rm  <= BLE_ROOM_NUMBER_MAX) {
            g_building   = bld;
            g_floor      = flr;
            g_room       = rm;
            g_room_valid = true;
            battery_data_set_room(bld, flr, rm);
        } else {
            LOGELN("[ble] NVS 里的房间设置越界，等待 App 配置");
        }
    }

    battery_data_set_capacity_kwh(g_prefs.getFloat(NVS_CAP, BATTERY_CAPACITY_KWH));

    if (g_prefs.isKey(NVS_WIFI_SSID) && g_prefs.isKey(NVS_WIFI_PASS)) {
        const String wifi_ssid = g_prefs.getString(NVS_WIFI_SSID, "");
        const String wifi_pass = g_prefs.getString(NVS_WIFI_PASS, "");
        if (wifi_ssid.length() > 0) {
            battery_data_set_wifi(wifi_ssid.c_str(), wifi_pass.c_str());
        }
    }

    LOGV("[ble] 获取间隔: %lu ms (%lu 小时, NVS %s)\n",
         (unsigned long)g_poll_interval_ms,
         (unsigned long)(g_poll_interval_ms / 3600000UL),
         (ms == g_poll_interval_ms) ? "ok" : "越界已钳制");
    LOGV("[ble] 背光亮度: %d%% (NVS)\n", g_brightness);
    LOGV("[ble] 氛围灯亮度: %d%% (NVS)\n", g_amb_bright);
    LOGV("[ble] 灯效: 强度 %d%% / 周期 %dms / 色相 ±%d° / 方向 %s (NVS)\n",
         ambient_light_get_flow_amp(), ambient_light_get_flow_ms(),
         ambient_light_get_hue_deg(),
         ambient_light_get_reverse() ? "反转" : "正序");
    if (g_room_valid) {
        LOGV("[ble] 查询房间: %d 号楼 / %d 层 / %d 室 (NVS，提交时楼栋映射由固件做)\n",
             g_building, g_floor, g_room);
    } else {
        LOGVLN("[ble] 查询房间: NVS 无记录，沿用 battery_data.h 的默认值");
    }
}

static void ble_prefs_save_poll(uint32_t ms)
{
    if (!g_prefs_ok) return;
    if (g_prefs.getUInt(NVS_POLL, 0) == ms) return;
    g_prefs.putUInt(NVS_POLL, ms);
}

static void ble_prefs_save_bright(int percent)
{
    if (!g_prefs_ok) return;
    if ((int)g_prefs.getUChar(NVS_BRIGHT, 0xFF) == percent) return;
    g_prefs.putUChar(NVS_BRIGHT, (uint8_t)percent);
}

static void ble_prefs_save_amb(int percent)
{
    if (!g_prefs_ok) return;
    if ((int)g_prefs.getUChar(NVS_AMB, 0xFF) == percent) return;
    g_prefs.putUChar(NVS_AMB, (uint8_t)percent);
}

static void ble_prefs_save_amb_tune(void)
{
    if (!g_prefs_ok) return;

    const uint8_t  fa = (uint8_t)ambient_light_get_flow_amp();
    const uint16_t fm = (uint16_t)ambient_light_get_flow_ms();
    const uint8_t  fh = (uint8_t)ambient_light_get_hue_deg();
    const uint8_t  rv = ambient_light_get_reverse() ? 1 : 0;

    if ((uint8_t)g_prefs.getUChar(NVS_AMB_FA, 0xFF) != fa) g_prefs.putUChar(NVS_AMB_FA, fa);
    if (g_prefs.getUShort(NVS_AMB_FM, 0xFFFF) != fm)       g_prefs.putUShort(NVS_AMB_FM, fm);
    if ((uint8_t)g_prefs.getUChar(NVS_AMB_FH, 0xFF) != fh) g_prefs.putUChar(NVS_AMB_FH, fh);
    if ((uint8_t)g_prefs.getUChar(NVS_AMB_RV, 0xFF) != rv) g_prefs.putUChar(NVS_AMB_RV, rv);
}

static void ble_prefs_save_room(int building, int floor, int room)
{
    if (!g_prefs_ok) return;
    if (g_prefs.getUInt(NVS_BLD, 0) == (uint32_t)building &&
        g_prefs.getUInt(NVS_FLR, 0) == (uint32_t)floor &&
        g_prefs.getUInt(NVS_ROOM, 0) == (uint32_t)room) {
        return;
    }
    g_prefs.putUInt(NVS_BLD, (uint32_t)building);
    g_prefs.putUInt(NVS_FLR, (uint32_t)floor);
    g_prefs.putUInt(NVS_ROOM, (uint32_t)room);
}

static void ble_prefs_save_cap(float kwh)
{
    if (!g_prefs_ok) return;
    if (fabsf(g_prefs.getFloat(NVS_CAP, -1.0f) - kwh) < 0.05f) return;
    g_prefs.putFloat(NVS_CAP, kwh);
}

static void ble_prefs_save_wifi(const char *ssid, const char *pass)
{
    if (!g_prefs_ok || ssid == NULL) return;

    const String old_ssid = g_prefs.getString(NVS_WIFI_SSID, "");
    const String old_pass = g_prefs.getString(NVS_WIFI_PASS, "");
    if (old_ssid == ssid && old_pass == (pass ? pass : "")) return;

    g_prefs.putString(NVS_WIFI_SSID, ssid);
    g_prefs.putString(NVS_WIFI_PASS, pass ? pass : "");
}

static void cal_format(const int16_t *cal, char *buf, size_t len)
{
    snprintf(buf, len, "%d,%d,%d,%d,%d,%d",
             (int)cal[0], (int)cal[1], (int)cal[2],
             (int)cal[3], (int)cal[4], (int)cal[5]);
}

static bool cal_parse(const char *s, int16_t *out)
{
    if (s == NULL) return false;
    while (*s == ' ') s++;
    if (*s == '\0') return false;

    int idx = 0;
    const char *p = s;
    while (*p != '\0' && idx < BLE_CAL_ITEMS) {
        char *end = NULL;
        long v = strtol(p, &end, 10);
        if (end == p) return false;
        if (v < -32768) v = -32768;
        if (v > 32767) v = 32767;
        out[idx++] = (int16_t)v;

        p = end;
        while (*p == ' ') p++;
        if (*p == ',') {
            p++;
            while (*p == ' ') p++;
        } else {
            break;
        }
    }
    return idx > 0;
}

static void room_format(char *buf, size_t len, int building, int floor, int room)
{
    snprintf(buf, len, "%d,%d,%d", building, floor, room);
}

static bool room_parse(const char *s, int *building, int *floor, int *room)
{
    if (s == NULL) return false;
    while (*s == ' ') s++;
    if (*s == '\0') return false;

    int v[3] = {0, 0, 0};
    const char *p = s;
    for (int i = 0; i < 3; i++) {
        char *end = NULL;
        long n = strtol(p, &end, 10);
        if (end == p) return false;
        if (n < 0) n = 0;
        if (n > 100000) n = 100000;
        v[i] = (int)n;

        p = end;
        while (*p == ' ') p++;
        if (i < 2) {
            if (*p != ',') return false;
            p++;
            while (*p == ' ') p++;
        }
    }
    if (*p != '\0') return false;

    if (v[0] < BLE_ROOM_BUILDING_MIN || v[0] > BLE_ROOM_BUILDING_MAX) return false;
    if (v[1] < BLE_ROOM_FLOOR_MIN    || v[1] > BLE_ROOM_FLOOR_MAX)    return false;
    if (v[2] < BLE_ROOM_NUMBER_MIN   || v[2] > BLE_ROOM_NUMBER_MAX)   return false;

    *building = v[0];
    *floor    = v[1];
    *room     = v[2];
    return true;
}

static bool ble_handle_command(const char *action, const char *value, bool has_value,
                               char *msg, size_t msg_len, bool *pending)
{
    if (pending != NULL) *pending = false;

    if (strcmp(action, "ping") == 0) {

        if (msg && msg_len) {
            snprintf(msg, msg_len, "%s", g_sleeping ? "asleep" : "awake");
        }
        return true;
    }

    if (strcmp(action, "brightness") == 0) {

        int b = has_value ? atoi(value) : g_brightness;
        if (b < 0) b = 0;
        if (b > 100) b = 100;

        if (g_sleeping && b != g_brightness) {

            ble_prefs_save_bright(b);
            if (pending != NULL) *pending = true;
            LOGV("[ble] 休眠中，亮度 %d%% 只存 NVS（当前仍 %d%%，重新上电生效）\n",
                 b, g_brightness);
        } else {
            g_brightness = b;
            if (g_bright_cb != NULL) {
                g_bright_cb(b);
            }
            ble_prefs_save_bright(b);
            LOGV("[ble] 设置亮度: %d%% (已存 NVS)\n", b);
        }
        if (msg && msg_len) snprintf(msg, msg_len, "%d", b);
        return true;
    }
    if (strcmp(action, "amb_bright") == 0) {

        int a = has_value ? atoi(value) : g_amb_bright;
        if (a < 0) a = 0;
        if (a > 100) a = 100;
        g_amb_bright = a;
        ambient_light_set_bright(a);
        ble_prefs_save_amb(a);
        LOGV("[ble] 氛围灯亮度: %d%% (已存 NVS)\n", a);
        if (msg && msg_len) snprintf(msg, msg_len, "%d", a);
        return true;
    }

    if (strcmp(action, "amb_flow_amp") == 0) {
        ambient_light_set_flow_amp(has_value ? atoi(value) : ambient_light_get_flow_amp());
        ble_prefs_save_amb_tune();
        const int v = ambient_light_get_flow_amp();
        LOGV("[ble] 流光强度: %d%% (已存 NVS)\n", v);
        if (msg && msg_len) snprintf(msg, msg_len, "%d", v);
        return true;
    }
    if (strcmp(action, "amb_flow_ms") == 0) {
        ambient_light_set_flow_ms(has_value ? atoi(value) : ambient_light_get_flow_ms());
        ble_prefs_save_amb_tune();
        const int v = ambient_light_get_flow_ms();
        LOGV("[ble] 流光周期: %d ms (已存 NVS)\n", v);
        if (msg && msg_len) snprintf(msg, msg_len, "%d", v);
        return true;
    }
    if (strcmp(action, "amb_hue") == 0) {
        ambient_light_set_hue_deg(has_value ? atoi(value) : ambient_light_get_hue_deg());
        ble_prefs_save_amb_tune();
        const int v = ambient_light_get_hue_deg();
        LOGV("[ble] 色相摆动: ±%d° (已存 NVS)\n", v);
        if (msg && msg_len) snprintf(msg, msg_len, "%d", v);
        return true;
    }
    if (strcmp(action, "amb_rev") == 0) {
        const bool rev = has_value ? (atoi(value) != 0) : ambient_light_get_reverse();
        ambient_light_set_reverse(rev);
        ble_prefs_save_amb_tune();
        const int v = ambient_light_get_reverse() ? 1 : 0;
        LOGV("[ble] 灯带方向: %s (已存 NVS)\n", v ? "反转" : "正序");
        if (msg && msg_len) snprintf(msg, msg_len, "%d", v);
        return true;
    }
    if (strcmp(action, "poll_interval") == 0) {
        uint32_t ms = has_value ? (uint32_t)atol(value) : g_poll_interval_ms;
        ms = clamp_poll_interval(ms);

        if (ms != g_poll_interval_ms) {
            g_poll_interval_ms = ms;
            ble_prefs_save_poll(ms);
        }
        LOGV("[ble] 设置获取间隔: %lu ms (%lu 小时, 已存 NVS%s)\n",
             (unsigned long)ms, (unsigned long)(ms / 3600000UL),
             g_sleeping ? "，休眠中，重新上电生效" : "");
        if (msg && msg_len) snprintf(msg, msg_len, "%lu", (unsigned long)ms);
        return true;
    }
    if (strcmp(action, "cap") == 0) {

        float kwh = has_value ? (float)atof(value) : battery_data_get_capacity_kwh();
        battery_data_set_capacity_kwh(kwh);
        const float cur = battery_data_get_capacity_kwh();
        ble_prefs_save_cap(cur);
        LOGV("[ble] 容量上限: %.1f 度 (已存 NVS)\n", (double)cur);
        if (msg && msg_len) snprintf(msg, msg_len, "%d", (int)(cur + 0.5f));
        return true;
    }
    if (strcmp(action, "wifi") == 0) {

        char want_ssid[BATTERY_WIFI_SSID_MAX] = {0};
        char want_pass[BATTERY_WIFI_PASS_MAX] = {0};
        bool has_param = false;

        if (has_value && value != NULL && value[0] == '{') {
            JsonDocument pdoc;
            if (deserializeJson(pdoc, value) == DeserializationError::Ok) {
                const char *s = pdoc["ssid"] | "";
                const char *p = pdoc["pass"] | "";
                strncpy(want_ssid, s, sizeof(want_ssid) - 1);
                strncpy(want_pass, p, sizeof(want_pass) - 1);
                has_param = true;
            }
        }

        if (has_value && !has_param) {
            if (msg && msg_len) snprintf(msg, msg_len, "bad wifi config");
            return false;
        }
        if (has_param) {
            if (want_ssid[strspn(want_ssid, " \t\r\n")] == '\0') {
                LOGE("[ble] WiFi 指令缺少 ssid\n");
                if (msg && msg_len) snprintf(msg, msg_len, "ssid required");
                return false;
            }

            battery_data_set_wifi(want_ssid, want_pass);

            char applied[BATTERY_WIFI_SSID_MAX] = {0};
            battery_data_get_wifi_ssid(applied, sizeof(applied));
            ble_prefs_save_wifi(applied, want_pass);
            LOGVLN("[ble] WiFi 配置已提交，等待完整配置后联网");
        }

        char cur[BATTERY_WIFI_SSID_MAX] = {0};
        battery_data_get_wifi_ssid(cur, sizeof(cur));
        if (msg && msg_len) snprintf(msg, msg_len, "%s", cur);
        return true;
    }
    if (strcmp(action, "fetch_now") == 0) {
        const bool queued = battery_data_fetch_now();
        if (!queued && msg && msg_len) snprintf(msg, msg_len, "not ready");
        return queued;
    }
    if (strcmp(action, "color") == 0) {

        uint32_t rgb = g_sleeping ? g_color_staged : g_color;
        if (has_value) {
            if (!parse_rgb888(value, &rgb)) {
                LOGE("[ble] 配色解析失败: \"%s\"\n", value ? value : "");
                if (msg && msg_len) snprintf(msg, msg_len, "bad color, want #RRGGBB");
                return false;
            }
        }
        rgb &= 0xFFFFFFu;

        if (g_sleeping) {

            if (rgb != g_color_staged) {
                g_color_staged = rgb;
                g_ui_dirty = true;
            }
            if (rgb != g_color && pending != NULL) {
                *pending = true;
            }
            LOGV("[ble] 休眠中，配色 #%06lX 只存 NVS（屏幕仍 #%06lX，重新上电生效）\n",
                 (unsigned long)rgb, (unsigned long)g_color);
        } else {
            g_color = rgb & 0xFFFFFFu;

            g_ui_dirty = true;
            LOGV("[ble] 设置电池配色: #%06lX\n", (unsigned long)g_color);
        }
        if (msg && msg_len) snprintf(msg, msg_len, "#%06lX", (unsigned long)rgb);
        return true;
    }
    if (strcmp(action, "cal") == 0) {

        int16_t *base = g_sleeping ? g_cal_staged : g_cal;
        if (has_value) {
            int16_t next[BLE_CAL_ITEMS];
            memcpy(next, base, sizeof(next));
            if (!cal_parse(value, next)) {
                LOGE("[ble] 校准参数解析失败: \"%s\"\n", value ? value : "");
                if (msg && msg_len) snprintf(msg, msg_len, "bad cal, want sat,light,gamma,r,g,b");
                return false;
            }
            bool changed = memcmp(next, base, sizeof(next)) != 0;
            memcpy(base, next, sizeof(next));
            if (g_sleeping) {
                if (changed) {
                    g_cal_dirty = true;
                }

                if (memcmp(g_cal_staged, g_cal, sizeof(g_cal)) != 0 && pending != NULL) {
                    *pending = true;
                }
                LOGV("[ble] 休眠中，校准只存 NVS（屏幕不变，重新上电生效）\n");
            } else {

                g_cal_dirty = true;
            }
        }

        char buf[48];
        cal_format(base, buf, sizeof(buf));
        LOGV("[ble] 颜色校准: %s\n", buf);
        if (msg && msg_len) snprintf(msg, msg_len, "%s", buf);
        return true;
    }
    if (strcmp(action, "liquid_fit") == 0) {

        liquid_fit_t want = liquid_fit_get();
        if (has_value && !liquid_fit_parse(value, &want)) {
            LOGE("[ble] 液面贴合解析失败: \"%s\"\n", value ? value : "");
            if (msg && msg_len) snprintf(msg, msg_len, "bad liquid_fit, want shell|gap");
            return false;
        }

        const liquid_fit_t eff = has_value ? liquid_fit_set(want) : want;
        LOGV("[ble] 液面贴合方式: %s\n", liquid_fit_tag(eff));
        if (msg && msg_len) snprintf(msg, msg_len, "%s", liquid_fit_tag(eff));
        return true;
    }
    if (strcmp(action, "room") == 0) {

        if (has_value) {
            int bld = 0, flr = 0, rm = 0;
            if (!room_parse(value, &bld, &flr, &rm)) {
                LOGE("[ble] 房间参数解析失败: \"%s\"\n", value ? value : "");
                if (msg && msg_len) snprintf(msg, msg_len, "bad room, want bld,floor,room");
                return false;
            }

            g_building   = bld;
            g_floor      = flr;
            g_room       = rm;
            g_room_valid = true;
            ble_prefs_save_room(bld, flr, rm);

            battery_data_set_room(bld, flr, rm);
        } else if (!g_room_valid) {

            LOGVLN("[ble] 房间查询：当前无有效值（尚未对齐）");
            if (msg && msg_len) snprintf(msg, msg_len, "-");
            return true;
        }

        char buf[24];
        room_format(buf, sizeof(buf), g_building, g_floor, g_room);
        LOGV("[ble] 查询房间: %s（楼栋为原始值，提交时由固件映射）\n", buf);
        if (msg && msg_len) snprintf(msg, msg_len, "%s", buf);
        return true;
    }

    if (strcmp(action, "display") == 0) {
        disp_mode_t m = display_mode_get();
        bool ok = true;
        if (has_value) {
            if (strcmp(value, "b") == 0 || strcmp(value, "batt") == 0 || strcmp(value, "0") == 0) {
                m = DISP_BATT;
            } else if (strcmp(value, "s") == 0 || strcmp(value, "static") == 0 || strcmp(value, "1") == 0) {
                m = DISP_WALL_STATIC;
            } else if (strcmp(value, "a") == 0 || strcmp(value, "anim") == 0 || strcmp(value, "2") == 0) {
                m = DISP_WALL_ANIM;
            } else {
                ok = false;
            }
        }
        if (!ok) {
            if (msg && msg_len) snprintf(msg, msg_len, "bad display, want b/s/a");
            return false;
        }
        display_mode_request(m);
        if (msg && msg_len) snprintf(msg, msg_len, "%s", display_mode_tag());
        return true;
    }

    if (strcmp(action, "wp_caps") == 0) {
        if (msg && msg_len) {
            if (has_value && atoi(value) == 3)
                snprintf(msg, msg_len, "vid3:%lu:%u:24:30", (unsigned long)media_store_capacity(), MEDIA_VIDEO_FRAMES);
            else if (has_value && atoi(value) == 2)
                snprintf(msg, msg_len, "jpeg2:%lu:%u", (unsigned long)media_store_capacity(), MEDIA_VIDEO_FRAMES);
            else snprintf(msg, msg_len, "jpeg1");
        }
        return true;
    }

    if (strcmp(action, "wp_ap") == 0) {
        if (!has_value || !wp_wifi_request(value)) return false;
        *pending = true;
        return true;
    }
    if (strcmp(action, "wp_close") == 0) {
        if (has_value) wp_wifi_cancel(value);
        return true;
    }
    if (strcmp(action, "wp_begin") == 0) {
        if (wp_wifi_active() || media_store_upload_active()) return false;
        if (!has_value) {
            if (msg && msg_len) snprintf(msg, msg_len, "need len");
            return false;
        }
        uint32_t total = (uint32_t)strtoul(value, NULL, 10);
        char why[40] = {0};
        if (!media_store_upload_begin(total, why, sizeof(why))) {
            LOGE("[ble] wp_begin 拒绝: %s\n", why);
            if (msg && msg_len) snprintf(msg, msg_len, "%s", why);
            return false;
        }
        if (msg && msg_len) snprintf(msg, msg_len, "%lu", (unsigned long)total);
        return true;
    }

    if (strcmp(action, "wp_abort") == 0) {
        if (wp_wifi_active()) return false;
        media_store_upload_abort("app abort");
        if (msg && msg_len) snprintf(msg, msg_len, "aborted");
        return true;
    }

    return false;
}

void ble_bridge_set_brightness_cb(ble_brightness_cb_t cb)
{
    g_bright_cb = cb;
}

void ble_bridge_set_color_cb(ble_color_cb_t cb)
{
    g_color_cb = cb;
}

void ble_bridge_set_cal_cb(ble_cal_cb_t cb)
{
    g_cal_cb = cb;
}

void ble_bridge_set_activity_cb(ble_activity_cb_t cb)
{
    g_activity_cb = cb;
}

void ble_bridge_set_cal_cache(const int16_t *cal)
{
    if (cal == NULL) return;
    memcpy(g_cal, cal, sizeof(g_cal));
    memcpy(g_cal_staged, cal, sizeof(g_cal_staged));
    g_cal_dirty = false;
    char buf[48];
    cal_format(g_cal, buf, sizeof(buf));
    LOGV("[ble] 校准缓存对齐: %s\n", buf);
}

void ble_bridge_get_cal(int16_t *out)
{
    if (out != NULL) {
        memcpy(out, g_cal, sizeof(g_cal));
    }
}

void ble_bridge_init(ble_command_cb_t cmd_cb)
{
    g_cmd_cb = cmd_cb;

    /* 广播前恢复持久化参数，确保首帧回传实际值。 */

    ble_prefs_load();

    BLEDevice::init(BLE_DEVICE_NAME);

    BLEDevice::setMTU(BLE_MTU_SIZE);
    g_server = BLEDevice::createServer();
    g_server->setCallbacks(new ServerCallbacks());

    BLEService *service = g_server->createService(BLE_SERVICE_UUID);

    g_char_data = service->createCharacteristic(
        BLE_CHAR_DATA_UUID,
        BLECharacteristic::PROPERTY_READ | BLECharacteristic::PROPERTY_NOTIFY);
    g_char_data->addDescriptor(new BLE2902());

    g_char_cmd = service->createCharacteristic(
        BLE_CHAR_CMD_UUID,
        BLECharacteristic::PROPERTY_WRITE);
    g_char_cmd->setCallbacks(new CmdCallbacks());

    g_char_ack = service->createCharacteristic(
        BLE_CHAR_ACK_UUID,
        BLECharacteristic::PROPERTY_NOTIFY);
    g_char_ack->addDescriptor(new BLE2902());

    g_char_wp = service->createCharacteristic(
        BLE_CHAR_WP_UUID,
        BLECharacteristic::PROPERTY_WRITE_NR | BLECharacteristic::PROPERTY_WRITE);
    g_char_wp->setCallbacks(new WpCallbacks());

    g_char_wpstat = service->createCharacteristic(
        BLE_CHAR_WPSTAT_UUID,
        BLECharacteristic::PROPERTY_NOTIFY);
    g_char_wpstat->addDescriptor(new BLE2902());

    service->start();

    media_relay_attach(g_server);

    media_store_set_event_cb(ble_bridge_notify_wp);

    BLEAdvertising *adv = BLEDevice::getAdvertising();
    adv->addServiceUUID(BLE_SERVICE_UUID);
    adv->setScanResponse(true);
    adv->setMinPreferred(0x06);
    adv->setMinPreferred(0x12);
    BLEDevice::startAdvertising();

    LOGILN("[ble] BLE 服务已启动，广播中...");
}

void ble_bridge_tick(void)
{

    if (g_adv_resume) {
        g_adv_resume = false;
        uint16_t live = (g_server != NULL) ? g_server->getConnectedCount() : 0;

        BLEDevice::startAdvertising();
        LOGV("[ble] 连接后恢复广播（在线 %u 条 / 上限 %d）\n",
             (unsigned)live, BLE_MAX_LINKS);
    }

    /* 待应用设置须在断链提前返回前处理。 */

    if (g_ui_dirty) {
        g_ui_dirty = false;
        if (g_color_cb != NULL) g_color_cb(g_sleeping ? g_color_staged : g_color);
    }

    if (g_cal_dirty) {
        g_cal_dirty = false;
        if (g_cal_cb != NULL) g_cal_cb(g_sleeping ? g_cal_staged : g_cal);
    }

    if (!g_connected) {
        return;
    }
    uint32_t now = millis();

    if (g_push_pending) {
        g_push_pending = false;
        s_hello_ms = now;
        send_hello_frame();
        send_battery_frame();
        return;
    }

    if (s_hello_burst > 0 && now - s_hello_ms >= 600UL) {
        s_hello_burst--;
        s_hello_ms = now;
        send_hello_frame();
    }

    if ((g_has_last || !FW_IS_COMMUNITY) && now - g_last_push_ms >= 5000UL) {
        send_battery_frame();
    }

    static char s_last_disp = 0;
    const char *tag = display_mode_tag();
    if (tag[0] != s_last_disp) {
        s_last_disp = tag[0];
        if (g_has_last) {
            send_battery_frame();
        }
    }
}

static void send_hello_frame(void)
{
    if (!g_connected || g_char_data == NULL) {
        return;
    }

    JsonDocument doc;
    doc["type"]  = "hello";
    doc["ed"]    = FW_EDITION_TAG;
    doc["name"]  = FW_EDITION_NAME;
    doc["src"]   = FW_EDITION_SOURCE;
    doc["proto"] = 1;
    doc["ts"]    = (long)millis();

    String out;
    serializeJson(doc, out);
    g_char_data->setValue(out.c_str());
    g_char_data->notify();

    LOGV("[ble] hello 已发送: ed=%s (%s, 数据源=%s)\n",
         FW_EDITION_TAG, FW_EDITION_NAME, FW_EDITION_SOURCE);
}

static void send_battery_frame(void)
{
    if (!g_connected || g_char_data == NULL) return;
    if (!g_has_last) {
        if (FW_IS_COMMUNITY) return;
        g_char_data->setValue("{\"type\":\"no_reading\"}");
        g_char_data->notify();
        g_last_push_ms = millis();
        return;
    }

    JsonDocument doc;
    doc["type"] = "data";

    doc["ed"] = FW_EDITION_TAG;
    doc["kwh"] = g_last_battery.kwh;
    doc["percent"] = g_last_battery.percent;
    doc["days"] = g_last_battery.days;

    doc["bright"] = g_brightness;

    doc["poll"] = g_poll_interval_ms;

    char color_str[10];
    snprintf(color_str, sizeof(color_str), "#%06lX", (unsigned long)g_color);
    doc["color"] = color_str;

    char cal_str[48];
    cal_format(g_cal, cal_str, sizeof(cal_str));
    doc["cal"] = cal_str;

    if (g_room_valid) {
        doc["bld"]  = g_building;
        doc["flr"]  = g_floor;
        doc["room"] = g_room;
    }

    doc["cap"] = (int)(battery_data_get_capacity_kwh() + 0.5f);

    doc["fit"] = liquid_fit_code(liquid_fit_get());

    doc["vbat"]  = vbat_get_mv();
    doc["vbatp"] = vbat_get_percent();

    doc["sleep"] = g_sleeping ? 1 : 0;

    doc["disp"] = display_mode_tag();

    String out;
    serializeJson(doc, out);

    static const char *const kDropOrder[] = {"cal", "fit", "cap", "vbatp"};
    for (size_t i = 0;
         i < sizeof(kDropOrder) / sizeof(kDropOrder[0]) && (int)out.length() > (BLE_MTU_SIZE - 3);
         i++) {
        if (doc[kDropOrder[i]].isNull()) continue;
        doc.remove(kDropOrder[i]);
        out = "";
        serializeJson(doc, out);
        LOGE("[ble] 警告: data 帧超长，已丢弃字段 \"%s\" 后重发（现 %u 字节 / 上限 %d）\n",
             kDropOrder[i], (unsigned)out.length(), BLE_MTU_SIZE - 3);
    }
    if ((int)out.length() > (BLE_MTU_SIZE - 3)) {

        LOGE("[ble] 错误: data 帧 %u 字节仍 > MTU 载荷 %d，尾部会被截断\n",
             (unsigned)out.length(), BLE_MTU_SIZE - 3);
    }
    g_char_data->setValue(out.c_str());
    g_char_data->notify();
    g_last_push_ms = millis();
}

void ble_bridge_notify_battery(const ble_battery_t *data)
{
    if (data == NULL) {
        g_has_last = false;
        send_battery_frame();
        return;
    }

    g_last_battery = *data;
    g_has_last = true;

    if (!g_connected) {
        return;
    }
    send_battery_frame();
}

void ble_bridge_send_ack(const char *action, bool ok, const char *msg, bool pending)
{
    if (!g_connected || g_char_ack == NULL) {
        return;
    }

    JsonDocument doc;
    doc["type"] = "ack";
    doc["action"] = action;
    doc["ok"] = ok;
    doc["msg"] = msg ? msg : "";

    doc["pending"] = pending ? 1 : 0;

    String out;
    serializeJson(doc, out);
    g_char_ack->setValue(out.c_str());
    g_char_ack->notify();
}

bool ble_bridge_is_connected(void)
{
    return g_connected;
}

void ble_bridge_notify_wp(const char *state, uint32_t got, uint32_t total, const char *msg)
{
    if (!g_connected || g_char_wpstat == NULL) {
        return;
    }

    JsonDocument doc;
    doc["t"]   = "wp";
    doc["st"]  = state ? state : "";
    doc["got"] = got;
    doc["tot"] = total;
    if (msg != NULL && msg[0] != '\0') {
        doc["m"] = msg;
    }

    String out;
    serializeJson(doc, out);
    g_char_wpstat->setValue(out.c_str());
    g_char_wpstat->notify();
}

void ble_bridge_set_sleeping(bool sleeping)
{
    if (g_sleeping == sleeping) {
        return;
    }
    g_sleeping = sleeping;

    if (!sleeping) {
        if (g_color_staged != g_color) {
            g_color = g_color_staged;
            g_ui_dirty = true;
        }
        if (memcmp(g_cal_staged, g_cal, sizeof(g_cal)) != 0) {
            memcpy(g_cal, g_cal_staged, sizeof(g_cal));
            g_cal_dirty = true;
        }

        if (g_prefs_ok) {
            int b = (int)g_prefs.getUChar(NVS_BRIGHT, g_brightness);
            if (b < 0) b = 0;
            if (b > 100) b = 100;
            if (b != g_brightness) {
                g_brightness = b;
                if (g_bright_cb != NULL) {
                    g_bright_cb(b);
                }
            }
        }
    }

    LOGI("[ble] 设备%s休眠（%s）\n",
         sleeping ? "进入" : "退出",
         sleeping ? "App 静默 2 分钟，改动只存 NVS" : "App 又有活动，改动恢复立即生效");

    if (g_connected) {
        send_battery_frame();
    }
}

bool ble_bridge_is_sleeping(void)
{
    return g_sleeping;
}

uint32_t ble_bridge_get_poll_interval(void) { return g_poll_interval_ms; }
int ble_bridge_get_brightness(void) { return g_brightness; }
uint32_t ble_bridge_get_color(void) { return g_color; }

void ble_bridge_set_color_cache(uint32_t rgb)
{

    g_color = rgb & 0xFFFFFFu;
    g_color_staged = g_color;
    LOGV("[ble] 配色缓存对齐 #%06lX\n", (unsigned long)g_color);
}
