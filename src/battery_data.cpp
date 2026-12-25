#include "battery_data.h"
#include "fw_log.h"
#include "vbat_monitor.h"

#include <WiFi.h>
#include <HTTPClient.h>
#include <ArduinoJson.h>
#include <strings.h>
#include <Preferences.h>
#include <math.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/queue.h>
#include <string.h>
#include <atomic>

#include <esp_attr.h>
#include <esp_random.h>

extern "C" uint64_t esp_clk_rtc_time(void) __attribute__((weak));

static battery_data_t g_battery = {0};
static battery_data_cb_t g_cb = NULL;
static uint32_t g_last_poll_ms = 0;
static uint32_t g_last_wifi_retry_ms = 0;
static bool g_wifi_up = false;

static uint32_t g_poll_interval_ms = BATTERY_POLL_INTERVAL_MS;

static float s_capacity_kwh = BATTERY_CAPACITY_KWH;
/* BLE 回调只标记变更；主循环负责重算和更新 LVGL。 */
static volatile bool s_capacity_dirty = false;

static float capacity_kwh(void)
{
    return (s_capacity_kwh >= 1.0f) ? s_capacity_kwh : 1.0f;
}

#if FW_IS_COMMUNITY

static int           s_comm_pct   = -2;
static bool          s_comm_first = true;
static volatile bool s_comm_force = false;

static bool comm_fill(battery_data_t *d)
{
    const int pct = vbat_get_percent();
    if (!vbat_is_valid() || pct < 0) {
        return false;
    }

    const int   mv  = vbat_get_mv();
    const float cap = capacity_kwh();

    d->quantity = cap * (float)pct / 100.0f;
    d->percent  = pct;
    d->days     = 0;
    snprintf(d->unit, sizeof(d->unit), "%s", "度");
    d->valid    = true;

    snprintf(d->raw_text, sizeof(d->raw_text),
             "vbat %d mV -> %d%% (cap %.0f kWh)", mv, pct, (double)cap);
    return true;
}

static void comm_sync(bool force)
{
    battery_data_t tmp;
    memset(&tmp, 0, sizeof(tmp));

    if (!comm_fill(&tmp)) {

        if (s_comm_pct == -2) {
            LOGELN("[battery] 社区版: 板载电池读数无效（没接电池 / 分压未焊？）");
            s_comm_pct = -1;
        }
        return;
    }

    if (!force && tmp.percent == s_comm_pct && g_battery.valid) {
        return;
    }

    s_comm_pct = tmp.percent;
    g_battery  = tmp;

    if (g_cb != NULL) {
        g_cb(&g_battery);
    }
    LOGI("[battery] 社区版电量: %.1f %s (%d%%, vbat %d mV)\n",
         (double)g_battery.quantity, g_battery.unit, g_battery.percent,
         vbat_get_mv());
}

#endif

static bool     g_sleeping = false;
static uint32_t g_boot_ms  = 0;
static uint32_t g_last_activity_ms = 0;
static bool     g_got_once      = false;
static bool     g_wifi_gave_up  = false;

static bool g_wifi_begun = false;

struct Provisioning {
    char ssid[BATTERY_WIFI_SSID_MAX];
    char pass[BATTERY_WIFI_PASS_MAX];
    uint32_t room;
};
static portMUX_TYPE s_config_lock = portMUX_INITIALIZER_UNLOCKED;
static Provisioning s_config = {};
static Provisioning s_active = {};
static bool s_config_applied = false;
static bool s_waited_for_config = false;
static std::atomic<uint32_t> g_force_fetch{0};
static std::atomic<uint32_t> g_app_activity{0};

static Provisioning config_snapshot(void)
{
    portENTER_CRITICAL(&s_config_lock);
    const Provisioning config = s_config;
    portEXIT_CRITICAL(&s_config_lock);
    return config;
}

static uint32_t room_key(int building, int floor, int room)
{
    return (uint32_t)building * 1000000u + (uint32_t)floor * 10000u + (uint32_t)room;
}

static bool configured(const Provisioning &config)
{
    return config.ssid[0] != '\0' && config.room != 0;
}

#define BATT_CACHE_MAGIC 0xB47A0002u

typedef struct {
    uint32_t magic;
    uint32_t boot_cnt;
    uint32_t last_ok_ms;
    float    quantity;
    int32_t  percent;
    int32_t  days;
    int16_t  building;     /* 取这条读数时用的房间：换房间必须作废，否则会
                            * 把上一个宿舍的电量当成新宿舍的显示出来 */
    int16_t  floor;
    int16_t  room;
    uint8_t  valid;
    char     unit[8];
} batt_cache_t;

RTC_DATA_ATTR static batt_cache_t s_cache = {};

static inline bool rtc_clock_ok(void)
{
    return esp_clk_rtc_time != NULL;
}

static inline uint32_t rtc_now_ms(void)
{

    if (esp_clk_rtc_time == NULL) return millis();
    return (uint32_t)(esp_clk_rtc_time() / 1000ULL);
}

static bool fetch_gap_ok(void)
{
    if (s_cache.magic != BATT_CACHE_MAGIC || !s_cache.valid) {
        return true;
    }
    if (s_cache.boot_cnt >= (uint32_t)BATTERY_SKIP_MAX_BOOTS) {
        return true;
    }

    if (!rtc_clock_ok()) {

        return false;
    }

    const uint32_t now = rtc_now_ms();
    if (now < s_cache.last_ok_ms) {

        return false;
    }
    return (uint32_t)(now - s_cache.last_ok_ms) >= BATTERY_FETCH_MIN_GAP_MS;
}

static void nvs_store(const battery_data_t *d)
{

    if (d == NULL || !d->valid) return;
    Preferences p;
    if (!p.begin("batt_cache", false)) return;
    batt_cache_t saved = {};
    if (p.getBytesLength("reading") != sizeof(saved) ||
        p.getBytes("reading", &saved, sizeof(saved)) != sizeof(saved) ||
        saved.magic != s_cache.magic || saved.valid != s_cache.valid ||
        saved.building != s_cache.building || saved.floor != s_cache.floor ||
        saved.room != s_cache.room || saved.quantity != d->quantity ||
        saved.percent != d->percent || saved.days != d->days ||
        strcmp(saved.unit, s_cache.unit) != 0) {
        p.putBytes("reading", &s_cache, sizeof(s_cache));
    }
    p.end();
}

static bool cache_matches(const batt_cache_t &cache)
{
    return cache.magic == BATT_CACHE_MAGIC && cache.valid &&
           room_key(cache.building, cache.floor, cache.room) == s_active.room;
}

/* 只恢复带房间标识的缓存。 */
static bool nvs_restore(battery_data_t *out)
{
    Preferences p;
    if (!p.begin("batt_cache", true)) return false;
    batt_cache_t saved = {};
    const bool ok = p.getBytesLength("reading") == sizeof(saved) &&
                    p.getBytes("reading", &saved, sizeof(saved)) == sizeof(saved);
    p.end();
    if (!ok || !cache_matches(saved)) return false;
    out->quantity = saved.quantity;
    out->percent = saved.percent;
    out->days = saved.days;
    snprintf(out->unit, sizeof(out->unit), "%.7s", saved.unit);
    out->valid = true;
    return true;
}

static void cache_store(const battery_data_t *d)
{
    if (d == NULL || !d->valid) return;

    s_cache.magic      = BATT_CACHE_MAGIC;
    s_cache.boot_cnt   = 0;
    s_cache.last_ok_ms = rtc_now_ms();
    s_cache.quantity   = d->quantity;
    s_cache.percent    = d->percent;
    s_cache.days       = d->days;
    s_cache.building   = (int16_t)(s_active.room / 1000000u);
    s_cache.floor      = (int16_t)(s_active.room / 10000u % 100u);
    s_cache.room       = (int16_t)(s_active.room % 10000u);
    s_cache.valid      = 1;
    strncpy(s_cache.unit, d->unit, sizeof(s_cache.unit) - 1);
    s_cache.unit[sizeof(s_cache.unit) - 1] = '\0';

    nvs_store(d);
}

static bool cache_restore(battery_data_t *out)
{
    if (s_cache.magic != BATT_CACHE_MAGIC || !s_cache.valid) return false;

    out->quantity = s_cache.quantity;
    out->percent  = s_cache.percent;
    out->days     = s_cache.days;
    out->valid    = true;
    strncpy(out->unit, s_cache.unit, sizeof(out->unit) - 1);
    out->unit[sizeof(out->unit) - 1] = '\0';
    return true;
}

static TaskHandle_t  s_fetch_task = NULL;
static QueueHandle_t s_result_q   = NULL;
static std::atomic<uint32_t> s_busy{0};
static uint32_t s_request_room = 0;
struct FetchResult {
    uint32_t room;
    battery_data_t data;
};

static std::atomic<uint32_t> g_fail_streak{0};

static int map_building(int building)
{
    if (building >= 1 && building <= 13) {
        return building + 27;
    }
    return building;
}

static bool json_find_float(const char *json, const char *key, float *out)
{
    if (json == NULL || key == NULL || out == NULL) {
        return false;
    }

    char pattern[32];
    snprintf(pattern, sizeof(pattern), "\"%s\"", key);

    const char *p = strstr(json, pattern);
    if (p == NULL) {
        return false;
    }

    p = strchr(p, ':');
    if (p == NULL) {
        return false;
    }
    p++;

    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
        p++;
    }

    char *end = NULL;
    float v = strtof(p, &end);
    if (end == p) {
        return false;
    }
    *out = v;
    return true;
}

static void build_roomverify(uint32_t key, char *out, size_t out_len)
{
    const int building = key / 1000000u;
    const int floor    = key / 10000u % 100u;
    const int room     = key % 10000u;
    const int mapped   = map_building(building);

    snprintf(out, out_len, "1-%d--%d-%d", mapped, floor, room);
}

namespace {
constexpr uint8_t kQueryUrl[] = {
    0xCF, 0xB0, 0x95, 0x8E, 0x68, 0x02, 0x7A, 0x5D, 0xEC, 0xC0, 0xA6, 0x93,
    0x67, 0x50, 0x5C, 0x23, 0x10, 0xF5, 0xC5, 0xAB, 0x9C, 0x69, 0x5C, 0x6C,
    0x6A, 0x45, 0xEE, 0xD7, 0xBD, 0x9D, 0x68, 0x43, 0x69, 0x07, 0xEE, 0xF3,
    0x94, 0xA8, 0x94, 0x6B, 0x48, 0x2D, 0x1D, 0xE3, 0xD4, 0xA1, 0xA4, 0xD5,
    0x64, 0x59, 0x30, 0x02, 0xE7, 0xD8, 0xA4, 0x9B, 0x98, 0x7D, 0x4D, 0x33,
    0x04, 0xF1, 0xD4, 0xE5, 0x93, 0x76, 0x40, 0x5A, 0x3E,
};
constexpr uint8_t kQueryHost[] = {
    0xC4, 0xA8, 0x8E, 0x8B, 0x7F, 0x48, 0x34, 0x0B, 0xE8, 0xCD, 0xBD, 0x83,
    0x74, 0x41, 0x44, 0x74, 0x42, 0xAD, 0xC6, 0xAF, 0x85, 0x65, 0x40, 0x2B,
    0x71, 0x1F, 0xF6, 0xDB,
};
constexpr uint8_t kQueryProductIds[][3] = {
    {0x91, 0xF2, 0xD1}, {0x90, 0xF6, 0xD7}, {0x90, 0xFD, 0xD5},
    {0x9F, 0xF4, 0xD6}, {0x9F, 0xF0, 0xD9},
};
constexpr uint8_t kQuerySchool[] = {0x95, 0xF1, 0xD0, 0xCB};
constexpr uint8_t kQueryBusiness[] = {0x95};
constexpr uint8_t kQueryMethod[] = {
    0xD4, 0xA5, 0x8C, 0x92, 0x77, 0x68, 0x27, 0x1D, 0xE8, 0xDE, 0xA8, 0x8B,
    0x44, 0x45, 0x49, 0x08, 0x18, 0xFB, 0xDC, 0x9D, 0x9F, 0x69, 0x51, 0x27,
};

template <size_t N>
void decode_query_text(const uint8_t (&encoded)[N], char (&out)[N + 1])
{
    for (size_t i = 0; i < N; ++i) {
        out[i] = static_cast<char>(encoded[i] ^ static_cast<uint8_t>(0xA7u + i * 29u));
    }
    out[N] = '\0';
}
} // namespace

static bool http_fetch_and_parse(uint32_t room, battery_data_t *out)
{
    if (room == 0 || out == NULL || WiFi.status() != WL_CONNECTED) {
        return false;
    }

    memset(out, 0, sizeof(*out));

    char roomverify[48];
    build_roomverify(room, roomverify, sizeof(roomverify));

    constexpr size_t count = sizeof(kQueryProductIds) / sizeof(kQueryProductIds[0]);
    char url[sizeof(kQueryUrl) + 1];
    char host[sizeof(kQueryHost) + 1];
    char product[sizeof(kQueryProductIds[0]) + 1];
    char school[sizeof(kQuerySchool) + 1];
    char business[sizeof(kQueryBusiness) + 1];
    char method[sizeof(kQueryMethod) + 1];
    decode_query_text(kQueryUrl, url);
    decode_query_text(kQueryHost, host);
    decode_query_text(kQueryProductIds[esp_random() % count], product);
    decode_query_text(kQuerySchool, school);
    decode_query_text(kQueryBusiness, business);
    decode_query_text(kQueryMethod, method);

    JsonDocument params;
    params["payProId"] = product;
    params["schoolcode"] = school;
    params["businesstype"] = business;
    params["roomverify"] = roomverify;

    String bizcontent;
    serializeJson(params, bizcontent);

    JsonDocument payload;
    payload["method"] = method;
    payload["bizcontent"] = bizcontent;

    String body;
    serializeJson(payload, body);

    LOGV("[battery] roomverify=%s\n", roomverify);
    LOGV("[battery] 请求体: %s\n", body.c_str());
    LOGV("[battery] 网络: ip=%s gw=%s dns=%s rssi=%d\n",
         WiFi.localIP().toString().c_str(),
         WiFi.gatewayIP().toString().c_str(),
         WiFi.dnsIP().toString().c_str(),
         (int)WiFi.RSSI());
    LOGV("[battery] 空闲堆: %u bytes\n", (unsigned)ESP.getFreeHeap());

    IPAddress ip;
    if (!WiFi.hostByName(host, ip)) {
        LOGELN("[battery] DNS 解析失败：检查网关/DNS，或 WiFi 没有真正连外网");
        return false;
    }
    LOGV("[battery] DNS: %s -> %s\n", host, ip.toString().c_str());

    HTTPClient http;
    http.setConnectTimeout(8000);
    http.setTimeout(15000);
    http.setReuse(false);
    http.setFollowRedirects(HTTPC_FORCE_FOLLOW_REDIRECTS);

    bool ok = false;

    if (!http.begin(url)) {
        LOGELN("[battery] http.begin 失败（URL 非法或内存不足）");
        return false;
    }

    http.addHeader("Content-Type", "application/json");
    http.addHeader("Accept", "application/json");
    http.addHeader("Connection", "close");

    int code = http.POST((uint8_t *)body.c_str(), body.length());
    LOGV("[battery] HTTP %d (%s)\n", code, http.errorToString(code).c_str());

    if (code == HTTP_CODE_OK) {
        String resp = http.getString();

        strncpy(out->raw_text, resp.c_str(), sizeof(out->raw_text) - 1);
        out->raw_text[sizeof(out->raw_text) - 1] = '\0';

        LOGV("[battery] 响应 %u 字节: %.400s\n", (unsigned)resp.length(), resp.c_str());

        JsonDocument doc;
        DeserializationError err = deserializeJson(doc, resp);
        if (err) {
            LOGE("[battery] JSON 解析失败: %s\n", err.c_str());
        } else {
            const char *rc = doc["returncode"] | "";
            const char *msg = doc["returnmsg"] | "";

            if (strcasecmp(rc, "SUCCESS") != 0) {
                LOGE("[battery] 接口返回失败: returncode=%s returnmsg=%s\n", rc, msg);
            } else {

                JsonDocument bdDoc;
                JsonObject bd = doc["businessData"].as<JsonObject>();
                if (bd.isNull()) {
                    const char *bdStr = doc["businessData"] | (const char *)NULL;
                    if (bdStr != NULL) {
                        if (deserializeJson(bdDoc, bdStr)) {
                            LOGELN("[battery] businessData 字符串二次解析失败");
                        } else {
                            bd = bdDoc.as<JsonObject>();
                        }
                    }
                }

                if (bd.isNull()) {
                    LOGVLN("[battery] businessData 为空");
                } else {

                    float quantity = -1.0f;
                    JsonVariant q = bd["quantity"];
                    if (q.is<float>()) {
                        quantity = q.as<float>();
                    } else if (q.is<const char *>()) {
                        quantity = atof(q.as<const char *>());
                    }

                    if (quantity < 0.0f) {
                        LOGVLN("[battery] businessData.quantity 缺失或不是数值");
                    } else {
                        out->quantity = quantity;
                        out->valid = true;

                        const char *unit = bd["quantityunit"] | "度";
                        strncpy(out->unit, unit, sizeof(out->unit) - 1);
                        out->unit[sizeof(out->unit) - 1] = '\0';

                        float pct = -1.0f;
                        JsonVariant p = bd["percent"];
                        if (p.is<float>()) {
                            pct = p.as<float>();
                        } else if (p.is<const char *>()) {
                            pct = atof(p.as<const char *>());
                        }
                        out->percent = (pct >= 0.0f)
                                           ? (int)pct
                                           : (int)(quantity / capacity_kwh() * 100.0f);
                        if (out->percent > 100) {
                            out->percent = 100;
                        }
                        if (out->percent < 0) {
                            out->percent = 0;
                        }

                        out->days = (int)(quantity / 5.0f);

                        LOGV("[battery] 解析成功: %.2f %s / %d%% / %d 天\n",
                             out->quantity, out->unit, out->percent, out->days);
                        ok = true;
                    }
                }
            }
        }
    } else if (code > 0) {

        String resp = http.getString();
        LOGV("[battery] HTTP 非 200，响应: %.400s\n", resp.c_str());
    }

    http.end();
    return ok;
}

/* HTTPS 在后台执行，结果经队列交给主循环。 */

static void fetch_worker(void *arg)
{
    (void)arg;

    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        FetchResult result;
        result.room = s_request_room;
        if (http_fetch_and_parse(result.room, &result.data)) {
            xQueueOverwrite(s_result_q, &result);
            g_fail_streak = 0;
        } else {
            if (g_fail_streak < 200) g_fail_streak++;
            LOGE("[battery] 拉取失败(后台任务)，连续第 %u 次\n",
                 (unsigned)g_fail_streak.load());
        }
        s_busy = false;
    }
}

bool battery_data_fetch_now(void)
{
#if FW_IS_COMMUNITY

    s_comm_force = true;
    return true;
#else
    if (s_fetch_task == NULL || s_result_q == NULL || !configured(config_snapshot())) return false;
    g_force_fetch = true;
    return true;
#endif
}

static void battery_enter_sleep(const char *why)
{
    if (g_sleeping) {
        return;
    }
    g_sleeping = true;

    LOGI("[battery] %s -> 关闭 WiFi 进入休眠（屏幕继续点亮，App 有活动会自动唤醒）\n", why);

    if (g_wifi_begun) {
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
        g_wifi_begun = false;
    }

    LOGV("[battery] WiFi 已关闭，剩余堆 %u 字节\n", (unsigned)ESP.getFreeHeap());
}

bool battery_data_is_sleeping(void)
{
#if FW_IS_COMMUNITY

    return false;
#else
    return g_sleeping;
#endif
}

static void battery_wake(const char *why)
{
    if (!g_sleeping || !configured(s_active)) return;
    g_sleeping = false;

    LOGI("[battery] %s -> 重新打开 WiFi\n", why);

    WiFi.mode(WIFI_STA);
    WiFi.begin(s_active.ssid, s_active.pass);
    g_wifi_begun = true;

    uint32_t now = millis();
    g_boot_ms           = now;
    g_last_poll_ms      = now;
    g_last_wifi_retry_ms = now;
    g_last_activity_ms  = now;

    g_got_once          = !fetch_gap_ok();
    g_wifi_gave_up      = false;
    g_wifi_up           = false;
}

void battery_data_note_activity(void)
{
#if FW_IS_COMMUNITY

    return;
#else
    g_app_activity = true;
#endif
}

void battery_data_init(battery_data_cb_t cb)
{
    g_cb = cb;

#if FW_IS_COMMUNITY

    memset(&g_battery, 0, sizeof(g_battery));
    g_battery.valid = false;
    s_comm_pct   = -2;
    s_comm_first = true;
    s_comm_force = false;

    LOGI("[battery] 社区版启动：数据源 = 板载电池（不启动 WiFi / 不建拉取任务）\n");
    return;
#else

    g_battery = {};
    if (s_cache.magic == BATT_CACHE_MAGIC && s_cache.boot_cnt < UINT32_MAX) {
        s_cache.boot_cnt++;
    }

    if (s_result_q == NULL) {
        s_result_q = xQueueCreate(1, sizeof(FetchResult));
    }
    if (s_fetch_task == NULL) {
        BaseType_t ret = xTaskCreatePinnedToCore(fetch_worker, "batt_fetch", 10240,
                                                  NULL, 1, &s_fetch_task, 0);
        if (ret != pdPASS) {
            s_fetch_task = NULL;
            LOGELN("[battery] 后台拉取任务创建失败");
        }
    }

    WiFi.persistent(false);
#endif
}

void battery_data_set_poll_interval(uint32_t ms)
{
    if (ms < BATTERY_POLL_INTERVAL_MIN_MS) {
        ms = BATTERY_POLL_INTERVAL_MIN_MS;
    }
    if (ms > BATTERY_POLL_INTERVAL_MAX_MS) {
        ms = BATTERY_POLL_INTERVAL_MAX_MS;
    }
    g_poll_interval_ms = ms;

    if (millis() - g_last_poll_ms > ms) {
        g_last_poll_ms = millis() - ms;
    }
    LOGI("[battery] 轮询间隔改为 %lu ms (%lu 小时)\n",
         (unsigned long)ms, (unsigned long)(ms / 3600000UL));
}

uint32_t battery_data_get_poll_interval(void)
{
    return g_poll_interval_ms;
}

void battery_data_set_capacity_kwh(float kwh)
{
    if (kwh < BATTERY_CAPACITY_KWH_MIN) kwh = BATTERY_CAPACITY_KWH_MIN;
    if (kwh > BATTERY_CAPACITY_KWH_MAX) kwh = BATTERY_CAPACITY_KWH_MAX;

    if (fabsf(kwh - s_capacity_kwh) < 0.05f) return;

    s_capacity_kwh = kwh;

    s_capacity_dirty = true;

    LOGI("[battery] 容量上限改为 %.1f 度（App 下发）\n", (double)s_capacity_kwh);
}

float battery_data_get_capacity_kwh(void)
{
    return s_capacity_kwh;
}

static void copy_trimmed(char *dst, size_t dst_len, const char *src)
{
    if (dst == NULL || dst_len == 0) return;
    dst[0] = '\0';
    if (src == NULL) return;

    while (*src == ' ' || *src == '\t' || *src == '\r' || *src == '\n') src++;
    size_t n = strlen(src);
    while (n > 0) {
        const char c = src[n - 1];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            n--;
        } else {
            break;
        }
    }
    if (n >= dst_len) n = dst_len - 1;
    memcpy(dst, src, n);
    dst[n] = '\0';
}

bool battery_data_set_wifi(const char *ssid, const char *pass)
{
    char new_ssid[BATTERY_WIFI_SSID_MAX];
    char new_pass[BATTERY_WIFI_PASS_MAX];
    copy_trimmed(new_ssid, sizeof(new_ssid), ssid);
    copy_trimmed(new_pass, sizeof(new_pass), pass);

    if (new_ssid[0] == '\0') return false;
    portENTER_CRITICAL(&s_config_lock);
    const bool changed = strcmp(new_ssid, s_config.ssid) != 0 ||
                         strcmp(new_pass, s_config.pass) != 0;
    if (changed) {
        strcpy(s_config.ssid, new_ssid);
        strcpy(s_config.pass, new_pass);
    }
    portEXIT_CRITICAL(&s_config_lock);
    return changed;
}

bool battery_data_get_wifi_ssid(char *out, size_t out_len)
{
    if (out == NULL || out_len == 0) return false;
    out[0] = '\0';
    const Provisioning config = config_snapshot();
    if (config.ssid[0] == '\0') return false;
    strncpy(out, config.ssid, out_len - 1);
    out[out_len - 1] = '\0';
    return true;
}

void battery_data_set_room(int building, int floor, int room)
{
    if (building < 1 || building > 99 || floor < 1 || floor > 99 ||
        room < 1 || room > 9999) return;
    portENTER_CRITICAL(&s_config_lock);
    s_config.room = room_key(building, floor, room);
    portEXIT_CRITICAL(&s_config_lock);
}

void battery_data_resume_sta(void)
{
#if !FW_IS_COMMUNITY
    if (!g_wifi_begun || g_sleeping || !configured(s_active)) return;
    g_wifi_up = false;
    g_last_wifi_retry_ms = g_boot_ms = millis();
    WiFi.begin(s_active.ssid, s_active.pass);
#endif
}

void battery_data_tick(void)
{
#if FW_IS_COMMUNITY

    bool force = s_comm_first || s_comm_force;
    s_comm_first = false;
    s_comm_force = false;

    if (s_capacity_dirty) {
        s_capacity_dirty = false;
        force = true;
    }

    comm_sync(force);
    return;
#else
    uint32_t now = millis();

    const Provisioning next = config_snapshot();
    if (!configured(next)) {
        s_waited_for_config = true;
        return;
    }

    const bool first = !s_config_applied;
    const bool room_changed = next.room != s_active.room;
    const bool wifi_changed = strcmp(next.ssid, s_active.ssid) != 0 ||
                              strcmp(next.pass, s_active.pass) != 0;
    if (first || room_changed || wifi_changed) {
        s_active = next;
        s_config_applied = true;
        if (room_changed) {
            if (s_waited_for_config || !cache_matches(s_cache)) s_cache.valid = 0;
            g_battery = {};
            if (first && !s_waited_for_config && !cache_restore(&g_battery)) {
                nvs_restore(&g_battery);
            }
            if (g_cb && (!first || g_battery.valid)) g_cb(&g_battery);
        }
        if (wifi_changed && g_wifi_begun) {
            WiFi.disconnect(true);
            g_wifi_begun = false;
        }
        g_sleeping = false;
        g_wifi_up = false;
        g_wifi_gave_up = first && !fetch_gap_ok();
        g_got_once = false;
        g_fail_streak = 0;
        g_last_activity_ms = g_boot_ms = now;
        g_last_wifi_retry_ms = now - BATTERY_WIFI_RETRY_MS;
        g_last_poll_ms = now - g_poll_interval_ms;
    }

    const bool activity = g_app_activity.exchange(false);
    const bool force = g_force_fetch.exchange(false);
    if (activity || force) {
        g_last_activity_ms = now;
        if (g_sleeping) {
            battery_wake("App 有数据往来");
            now = millis();
        }
        if (force) g_got_once = false;
        if (force || (g_wifi_gave_up && fetch_gap_ok())) {
            g_wifi_gave_up = false;
            g_boot_ms = now;
            g_last_wifi_retry_ms = now - BATTERY_WIFI_RETRY_MS;
            g_fail_streak = 0;
        }
    }

    if (s_capacity_dirty) {
        s_capacity_dirty = false;
        if (g_battery.valid) {
            int pct = (int)(g_battery.quantity / capacity_kwh() * 100.0f);
            if (pct > 100) pct = 100;
            if (pct < 0)   pct = 0;
            if (pct != g_battery.percent) {
                g_battery.percent = pct;
                cache_store(&g_battery);
                if (g_cb != NULL) {
                    g_cb(&g_battery);
                }
                LOGV("[battery] 按新容量上限 %.1f 度重算: %.1f %s -> %d%%\n",
                     (double)capacity_kwh(), (double)g_battery.quantity,
                     g_battery.unit, g_battery.percent);
            }
        }
    }

    /* 先消费取数结果并更新界面，再判断休眠。 */

    if (s_result_q != NULL) {
        FetchResult result;
        if (xQueueReceive(s_result_q, &result, 0) == pdTRUE &&
            result.room == s_active.room && result.room == config_snapshot().room) {
            g_battery = result.data;
            g_got_once = true;

            cache_store(&g_battery);
            if (g_cb != NULL) {
                g_cb(&g_battery);
            }
            LOGI("[battery] 电量更新: %.1f %s (%d%%)\n",
                 g_battery.quantity, g_battery.unit, g_battery.percent);
        }
    }

#if BATTERY_ONESHOT_FETCH

    if (!g_sleeping && now - g_last_activity_ms >= BATTERY_SLEEP_IDLE_MS) {
        battery_enter_sleep("App 已 2 分钟无操作");
        return;
    }
#endif

    if (g_sleeping) {
        return;
    }

    if (WiFi.status() != WL_CONNECTED) {
        g_wifi_up = false;
#if BATTERY_ONESHOT_FETCH

        if (g_wifi_gave_up) {
            static uint32_t s_gap_check_ms = 0;
            if (now - s_gap_check_ms >= 5000UL) {
                s_gap_check_ms = now;
                if (fetch_gap_ok()) {
                    g_wifi_gave_up = false;
                    g_boot_ms = now;
                    g_last_wifi_retry_ms = now - BATTERY_WIFI_RETRY_MS;
                    g_fail_streak = 0;
                    LOGVLN("[battery] 缓存已超时/失效 -> 重新打开取数窗口");
                }
            }
            if (g_wifi_gave_up) {
                return;
            }
        }
#endif
        if (now - g_last_wifi_retry_ms >= BATTERY_WIFI_RETRY_MS) {
            g_last_wifi_retry_ms = now;
            LOGV("[battery] WiFi 未连接, 状态=%d, %s\n",
                 WiFi.status(), g_wifi_begun ? "重连中..." : "首次连接...");
            /* 尚未 begin 时，reconnect 无效。 */
            WiFi.mode(WIFI_STA);
            if (g_wifi_begun) {
                WiFi.reconnect();
            } else {
                WiFi.begin(s_active.ssid, s_active.pass);
                g_wifi_begun = true;
            }
        }
#if BATTERY_ONESHOT_FETCH

        if (now - g_boot_ms >= BATTERY_BOOT_FETCH_WINDOW_MS) {
            g_wifi_gave_up = true;
            LOGVLN("[battery] WiFi 重试窗口用完，停止重连（App 有活动会重新开窗）");
        }
#endif
        return;
    }

    if (!g_wifi_up) {
        g_wifi_up = true;
        g_last_poll_ms = now - g_poll_interval_ms;
        LOGI("[battery] WiFi 已连接, IP=%s, 立即拉取\n",
             WiFi.localIP().toString().c_str());
    }

    if (force) {
        g_got_once = false;
        g_last_poll_ms = now - g_poll_interval_ms;
    }

#if BATTERY_ONESHOT_FETCH

    if (g_got_once) {
        return;
    }

    if (g_wifi_gave_up) {
        return;
    }

    if (g_fail_streak >= 3 && !s_busy) {
        g_wifi_gave_up = true;
        LOGELN("[battery] 连续 3 次拉取失败，停止重试（App 有活动会重新开窗）");
        return;
    }

    if (now - g_boot_ms >= BATTERY_BOOT_FETCH_WINDOW_MS && !s_busy) {
        g_wifi_gave_up = true;
        LOGVLN("[battery] WiFi 重试窗口用完仍没取到电量，停止重试");
        return;
    }
    if (!s_busy && now - g_last_poll_ms >= BATTERY_ONESHOT_RETRY_MS) {
        g_last_poll_ms = now;
        if (s_fetch_task != NULL && s_result_q != NULL) {
            s_request_room = s_active.room;
            s_busy = true;
            xTaskNotifyGive(s_fetch_task);
        }
    }
#else

    if (!s_busy && now - g_last_poll_ms >= g_poll_interval_ms) {
        g_last_poll_ms = now;
        if (s_fetch_task != NULL && s_result_q != NULL) {
            s_request_room = s_active.room;
            s_busy = true;
            xTaskNotifyGive(s_fetch_task);
        }
    }
#endif
#endif
}
