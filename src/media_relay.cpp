#include "media_relay.h"
#include "fw_log.h"
#include "media_store.h"

#include <BLEDevice.h>
#include <BLEServer.h>
#include <BLE2902.h>
#include <esp_heap_caps.h>
#include <stdio.h>

#if defined(CONFIG_BLUEDROID_ENABLED)
#include <esp_gatts_api.h>
#endif

#define CONN_NONE 0xFFFF

static uint16_t g_conn_phone = CONN_NONE;

static volatile uint32_t g_last_phone_rx_ms = 0;
static volatile uint32_t g_session_id = 0;
static bool g_wait_new_state = false; // 仅在手机写回调中访问

uint32_t media_relay_session_id(void) { return g_session_id; }
static uint16_t g_conn_pc    = CONN_NONE;

static BLECharacteristic *g_ch_cmd    = NULL;
static BLECharacteristic *g_ch_event  = NULL;
static BLECharacteristic *g_ch_report = NULL;
static BLECharacteristic *g_ch_state  = NULL;

static bool g_ready = false;

static char   g_state[MEDIA_STATE_MAX];
static size_t g_state_len = 0;
static bool   g_state_dirty = false;

#define TXQ_DEPTH 8
#define TXQ_ITEM_MAX 24

typedef struct {
    uint8_t len;
    uint8_t data[TXQ_ITEM_MAX];
} tx_item_t;

static tx_item_t g_txq[TXQ_DEPTH];
static volatile uint8_t g_tx_head = 0;
static volatile uint8_t g_tx_tail = 0;

static volatile bool g_caps_dirty = false;

static uint32_t g_caps_sent_ms = 0;

static volatile bool     g_relay_off    = false;

static volatile uint32_t g_relay_off_ms = 0;

#define RELAY_OFF_TTL_MS  8000u

static uint8_t *g_cov_rx    = NULL;
static uint8_t *g_cov_ready = NULL;
static size_t   g_cov_total = 0;
static size_t   g_cov_got = 0;
static uint16_t g_cov_seq = 0;
static uint16_t g_cov_w = 0;
static uint16_t g_cov_h = 0;
static uint32_t g_cov_crc_exp = 0;
static uint32_t g_cov_crc_ok  = 0;
static bool     g_cov_open = false;
static uint32_t g_cov_last_ms = 0;

static uint32_t g_n_cmd_rx = 0;
static uint32_t g_n_cmd_fwd = 0;
static uint32_t g_n_cmd_drop = 0;
static uint32_t g_n_state_rx = 0;
static uint32_t g_n_state_fwd = 0;
static uint32_t g_n_cover_ok = 0;
static uint32_t g_n_cover_fail = 0;

static uint32_t g_state_log_ms = 0;

static inline uint16_t rd_u16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool send_to(BLECharacteristic *ch, uint16_t conn, const uint8_t *data, size_t len)
{
    if (ch == NULL || data == NULL || len == 0) return false;

    BLEServer *srv = BLEDevice::getServer();
    if (srv == NULL || srv->getConnectedCount() == 0) return false;

    if (conn != CONN_NONE) {
        uint16_t mtu = srv->getPeerMTU(conn);
        size_t max_payload = (mtu > 3) ? (size_t)(mtu - 3) : 20;
        if (len > max_payload) {
            static uint32_t s_warn_ms = 0;
            if (millis() - s_warn_ms > 5000) {
                s_warn_ms = millis();
                LOGV("[mrelay] 帧 %u 字节 > conn %u 的 MTU 载荷 %u，暂不发送"
                     "（等对端 requestMtu(247)）\n",
                     (unsigned)len, (unsigned)conn, (unsigned)max_payload);
            }
            return false;
        }
    }

    ch->setValue((uint8_t *)data, len);
    ch->notify();
    return true;
}

static bool s_psram = false;
static bool s_psram_probed = false;

static void probe_psram(void)
{
    if (s_psram_probed) return;
    s_psram_probed = true;
    void *p = heap_caps_malloc(2048, MALLOC_CAP_SPIRAM);
    s_psram = (p != NULL);
    if (p) free(p);
}

/* 优先分配 PSRAM，失败才回退内部堆。 */
static void *art_alloc(size_t bytes)
{
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p == NULL) {

        p = heap_caps_malloc(bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    }
    return p;
}

static void art_free(uint8_t **p)
{
    if (*p) { free(*p); *p = NULL; }
}

/* 封面因内存不足丢弃时，稍后主动请求重发。 */

static bool     g_art_want = false;
static uint8_t  g_art_want_left = 0;
static uint32_t g_art_retry_at = 0;

static void art_mark_wanted(void)
{

    if (g_conn_phone == CONN_NONE) return;
    g_art_want = true;
    g_art_want_left = 10;

    g_art_retry_at = millis() + 2000UL;
}

static bool cover_ensure_buffers(void)
{
    if (g_cov_rx != NULL && g_cov_ready != NULL) return true;
    if (g_cov_rx == NULL)    g_cov_rx    = (uint8_t *)art_alloc(MEDIA_COVER_MAX);
    if (g_cov_ready == NULL) g_cov_ready = (uint8_t *)art_alloc(MEDIA_COVER_MAX);
    if (g_cov_rx == NULL || g_cov_ready == NULL) {

        art_free(&g_cov_rx);
        art_free(&g_cov_ready);
        LOGE("[mrelay] 封面缓冲分配失败（%u 字节 x2）：PSRAM=%s 内部空闲=%u 最大块=%u\n",
             (unsigned)MEDIA_COVER_MAX,
             s_psram ? "有" : "无（Tools → PSRAM 需选 OPI PSRAM）",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        art_mark_wanted();
        return false;
    }
    return true;
}

static void cover_abort(const char *why)
{
    if (!g_cov_open) return;
    g_cov_open = false;
    g_cov_got = 0;
    g_n_cover_fail++;

    LOGV("[mrelay] 封面作废: %s（已收 %u/%u）\n",
         why ? why : "?", (unsigned)g_cov_got, (unsigned)g_cov_total);
}

static void cover_on_start(const uint8_t *p, size_t n)
{
    if (n < 14) { g_n_cover_fail++; return; }

    uint32_t total = rd_u32(p + 2);
    uint16_t w = rd_u16(p + 6);
    uint16_t h = rd_u16(p + 8);
    uint32_t crc = rd_u32(p + 10);

    if (total == 0 || total > MEDIA_COVER_MAX || w == 0 || h == 0) {
        g_n_cover_fail++;
        LOGE("[mrelay] 封面 START 参数不合法: %u 字节 %ux%u（上限 %u）\n",
             (unsigned)total, (unsigned)w, (unsigned)h,
             (unsigned)MEDIA_COVER_MAX);
        g_cov_open = false;
        return;
    }
    if (!cover_ensure_buffers()) {
        g_cov_open = false;
        return;
    }

    g_cov_total   = total;
    g_cov_got     = 0;
    g_cov_seq     = 0;
    g_cov_w       = w;
    g_cov_h       = h;
    g_cov_crc_exp = crc;
    g_cov_last_ms = millis();
    g_cov_open    = true;
}

static void cover_on_data(const uint8_t *p, size_t n)
{
    if (n < 5 || !g_cov_open) return;

    uint16_t seq = rd_u16(p + 2);
    if (seq != g_cov_seq) {
        cover_abort("seq 不连续");
        return;
    }

    size_t plen = n - 4;
    if (g_cov_got + plen > g_cov_total) {
        cover_abort("数据超出声明长度");
        return;
    }

    memcpy(g_cov_rx + g_cov_got, p + 4, plen);
    g_cov_got += plen;
    g_cov_seq++;
    g_cov_last_ms = millis();
}

static void cover_on_end(const uint8_t *p, size_t n)
{
    if (n < 6 || !g_cov_open) return;

    uint32_t crc_declared = rd_u32(p + 2);
    g_cov_open = false;

    if (g_cov_got != g_cov_total) {
        g_n_cover_fail++;
        LOGV("[mrelay] 封面不完整: %u/%u 字节\n",
             (unsigned)g_cov_got, (unsigned)g_cov_total);
        return;
    }

    if (crc_declared != g_cov_crc_exp) {
        g_n_cover_fail++;
        LOGVLN("[mrelay] 封面 END 的 CRC 与 START 不一致，丢弃");
        return;
    }

    uint32_t real = media_crc32(0, g_cov_rx, g_cov_total);
    if (real != g_cov_crc_exp) {
        g_n_cover_fail++;
        LOGE("[mrelay] 封面 CRC 校验失败: 收到 %08lX / 期望 %08lX\n",
             (unsigned long)real, (unsigned long)g_cov_crc_exp);
        return;
    }

    uint8_t *t = g_cov_ready;
    g_cov_ready = g_cov_rx;
    g_cov_rx = t;
    g_cov_crc_ok = real;
    g_n_cover_ok++;
    g_art_want = false;
    LOGV("[mrelay] 封面就绪 %ux%u / %u 字节 / CRC %08lX\n",
         (unsigned)g_cov_w, (unsigned)g_cov_h,
         (unsigned)g_cov_total, (unsigned long)real);
}

static uint8_t *g_text_rx    = NULL;
static uint8_t *g_text_ready = NULL;
static size_t   g_text_total = 0;
static size_t   g_text_cap   = 0;
static size_t   g_text_got   = 0;
static uint16_t g_text_seq   = 0;
static uint16_t g_text_x = 0, g_text_y = 0, g_text_w = 0, g_text_h = 0;
static uint8_t  g_text_bpp = 4;
static uint16_t g_text_pal[MEDIA_TEXT_PAL_COLORS];
static uint32_t g_text_crc_exp = 0;
static uint32_t g_text_crc_ok  = 0;
static bool     g_text_open = false;
static uint32_t g_text_last_ms = 0;

static uint32_t g_text_t0 = 0;

/* 预存下一句，到目标时间再显示。 */

static uint16_t g_text_hold_ms = 0;
static uint32_t g_text_due_ms  = 0;
static uint32_t g_text_due_crc = 0;

static uint32_t g_text_due_target = 0;

static uint32_t g_text_ready_ms = 0;

#define MEDIA_TEXT_HOLD_MAX_MS  2000UL

static void text_abort(const char *why)
{
    if (!g_text_open) return;
    g_text_open = false;
    g_text_got = 0;
    LOGV("[mrelay] 文字位图作废: %s（已收 %u/%u）\n",
         why ? why : "?", (unsigned)g_text_got, (unsigned)g_text_total);
}

static bool text_ensure_buffers(size_t need)
{
    if (need > MEDIA_TEXT_MAX) need = MEDIA_TEXT_MAX;

    if (g_text_rx != NULL && g_text_ready != NULL && g_text_cap >= need) {
        g_text_total = need;
        return true;
    }

    const size_t cap = s_psram ? (size_t)MEDIA_TEXT_MAX : need;

    art_free(&g_text_rx);
    art_free(&g_text_ready);
    g_text_cap = 0;

    g_text_rx    = (uint8_t *)art_alloc(cap);
    g_text_ready = (uint8_t *)art_alloc(cap);
    if (g_text_rx == NULL || g_text_ready == NULL) {
        art_free(&g_text_rx);
        art_free(&g_text_ready);
        g_text_total = 0;
        LOGE("[mrelay] 文字位图缓冲分配失败（%u 字节 x2）：PSRAM=%s 内部空闲=%u 最大块=%u\n",
             (unsigned)need,
             s_psram ? "有" : "无（Tools → PSRAM 需选 OPI PSRAM）",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        art_mark_wanted();
        return false;
    }
    g_text_cap = cap;
    g_text_total = need;
    return true;
}

static bool s_reserve_warned = false;

void media_relay_reserve(void)
{
    probe_psram();

    /* 仅在有 PSRAM 时预留缓冲。 */

    if (s_psram) {
        cover_ensure_buffers();
        if (g_text_rx == NULL || g_text_ready == NULL) {
            g_text_rx    = (uint8_t *)art_alloc(MEDIA_TEXT_MAX);
            g_text_ready = (uint8_t *)art_alloc(MEDIA_TEXT_MAX);
            if (g_text_rx == NULL || g_text_ready == NULL) {
                art_free(&g_text_rx);
                art_free(&g_text_ready);
            } else {
                g_text_cap = MEDIA_TEXT_MAX;
            }
        }
    } else if (!s_reserve_warned) {
        s_reserve_warned = true;

        LOGELN("[mrelay] 未检测到 PSRAM：媒体通道改按需分配，屏上媒体页大概率不可用");
        LOGVLN("[mrelay]   → Arduino IDE: Tools → PSRAM → OPI PSRAM（N16R8 是八线）");
    }

    static bool s_reserve_logged = false;
    const bool all_ok = (g_cov_rx && g_cov_ready);
    if (!s_reserve_logged || (s_psram && !all_ok)) {
        s_reserve_logged = true;
        LOGV("[mrelay] 常驻缓冲预留: PSRAM=%s 封面=%s 文字=%s 内部空闲 %u 字节（最大块 %u）\n",
             s_psram ? "有" : "无",
             all_ok ? "就绪" : (s_psram ? "失败" : "按需"),
             (g_text_rx && g_text_ready) ? "就绪" : "按需",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
             (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    }
}

static void text_on_start(const uint8_t *p, size_t n)
{
    if (n < 47) {
        LOGE("[mrelay] 文字 START 长度不足 %u\n", (unsigned)n);
        return;
    }

    uint32_t total = rd_u32(p + 2);
    uint16_t x = rd_u16(p + 6);
    uint16_t y = rd_u16(p + 8);
    uint16_t w = rd_u16(p + 10);
    uint16_t h = rd_u16(p + 12);
    uint8_t  bpp = p[14];

    if (total == 0 || total > MEDIA_TEXT_MAX || w == 0 || h == 0 || bpp != 4) {
        LOGV("[mrelay] 文字 START 参数不合法: %u 字节 %ux%u bpp=%u（只认 4，请更新 App）\n",
             (unsigned)total, (unsigned)w, (unsigned)h, (unsigned)bpp);
        g_text_open = false;
        return;
    }
    /* 负载长度须与尺寸匹配，防止解码越界。 */

    const size_t expect = (size_t)((w + 1) / 2) * h;
    if (total != expect) {
        LOGV("[mrelay] 文字长度不一致: 声明 %u / 应为 %u（%ux%u@4bpp）\n",
             (unsigned)total, (unsigned)expect, (unsigned)w, (unsigned)h);
        g_text_open = false;
        return;
    }

    if (!text_ensure_buffers(total)) { g_text_open = false; return; }

    for (int i = 0; i < MEDIA_TEXT_PAL_COLORS; i++) {
        g_text_pal[i] = rd_u16(p + 15 + i * 2);
    }

    g_text_got     = 0;
    g_text_seq     = 0;
    g_text_t0      = millis();
    g_text_ready_ms = 0;
    g_text_x       = x;
    g_text_y       = y;
    g_text_w       = w;
    g_text_h       = h;
    g_text_bpp     = bpp;
    g_text_crc_exp = 0;

    g_text_hold_ms = (n >= 49) ? rd_u16(p + 47) : 0;
    if (g_text_hold_ms > MEDIA_TEXT_HOLD_MAX_MS) g_text_hold_ms = MEDIA_TEXT_HOLD_MAX_MS;

    const bool    has_dbg   = (n >= 53);
    const uint8_t dbg_caps  = has_dbg ? p[49] : 0;
    const uint8_t dbg_ahead = has_dbg ? p[50] : 0;
    const uint8_t dbg_aim   = has_dbg ? p[51] : 0;
    const uint8_t dbg_diag  = has_dbg ? p[52] : 0;

    if (n < 49) {
        LOGV("[mrelay] 文字 START %u 字节，无 hold 字段 —— App 未升级，预存不可用\n",
             (unsigned)n);
    } else if (g_text_hold_ms == 0) {

        char aim_txt[24];
        if (!has_dbg)        snprintf(aim_txt, sizeof(aim_txt), "无尾巴(旧App)");
        else if (dbg_aim == 0xFF) snprintf(aim_txt, sizeof(aim_txt), "n/a(无时间轴)");
        else                 snprintf(aim_txt, sizeof(aim_txt), "%ums", (unsigned)dbg_aim * 10U);

        char ahead_txt[16];
        if (has_dbg && dbg_ahead == 0xFF) snprintf(ahead_txt, sizeof(ahead_txt), "n/a");
        else snprintf(ahead_txt, sizeof(ahead_txt), "%ums", (unsigned)dbg_ahead * 10U);

        const bool need_caps = (uint32_t)(millis() - g_caps_sent_ms) > 10000UL;
        if (need_caps) g_caps_dirty = true;
        LOGV("[mrelay] 文字 START hold=0（caps=0x%02X ahead=%s aim=%s lyr=0x%02X）%s\n",
             (unsigned)dbg_caps, ahead_txt, aim_txt, (unsigned)dbg_diag,
             need_caps ? " → 补发能力通告" : "");
    }

    g_text_due_target = 0;
    if (g_text_hold_ms > 0) {
        g_text_due_target = millis() + g_text_hold_ms;
        if (g_text_due_target == 0) g_text_due_target = 1;
    }
    g_text_last_ms = millis();
    g_text_open    = true;
}

static void text_on_data(const uint8_t *p, size_t n)
{
    if (n < 5 || !g_text_open) return;

    uint16_t seq = rd_u16(p + 2);
    if (seq != g_text_seq) {
        text_abort("seq 不连续");
        return;
    }
    size_t plen = n - 4;
    if (g_text_got + plen > g_text_total) {
        text_abort("数据超出声明长度");
        return;
    }
    memcpy(g_text_rx + g_text_got, p + 4, plen);
    g_text_got += plen;
    g_text_seq++;
    g_text_last_ms = millis();
}

static void text_on_end(const uint8_t *p, size_t n)
{
    if (n < 6 || !g_text_open) return;

    uint32_t crc = rd_u32(p + 2);
    g_text_open = false;

    if (g_text_got != g_text_total) {
        LOGV("[mrelay] 文字位图不完整: %u/%u\n",
             (unsigned)g_text_got, (unsigned)g_text_total);
        return;
    }
    uint32_t real = media_crc32(0, g_text_rx, g_text_total);
    if (real != crc) {
        LOGV("[mrelay] 文字位图 CRC 失败: %08lX / %08lX\n",
             (unsigned long)real, (unsigned long)crc);
        return;
    }

    uint8_t *t = g_text_ready;
    g_text_ready = g_text_rx;
    g_text_rx = t;
    g_text_ready_ms = millis();

    if (g_text_hold_ms > 0) {
        g_text_due_crc = real;

        g_text_due_ms  = (g_text_due_target != 0) ? g_text_due_target
                                                  : (millis() + g_text_hold_ms);
        if (g_text_due_ms == 0) g_text_due_ms = 1;

        const int32_t slack = (int32_t)(g_text_due_ms - millis());
        LOGV("[mrelay] 文字位图预存 %ux%u @%u,%u / %u 字节 bpp=%u，"
             "%ums 后贴（自 START 起算，传输 %ums）\n",
             (unsigned)g_text_w, (unsigned)g_text_h,
             (unsigned)g_text_x, (unsigned)g_text_y,
             (unsigned)g_text_total, (unsigned)g_text_bpp,
             (unsigned)g_text_hold_ms,
             (unsigned)(millis() - g_text_t0));
        if (slack < 0) {
            LOGV("[mrelay] ⚠ 这句必晚 %ld ms：传输 %u ms 已经超过 hold=%u "
                 "（App 提前量不够，调大 aimFor 或减少片数）\n",
                 (long)(-slack), (unsigned)(millis() - g_text_t0),
                 (unsigned)g_text_hold_ms);
        }
        g_text_hold_ms = 0;
        return;
    }
    g_text_crc_ok = real;

    g_text_due_ms  = 0;
    g_text_due_crc = 0;

    LOGV("[mrelay] 文字位图就绪 %ux%u @%u,%u / %u 字节 bpp=%u，传输 %ums\n",
         (unsigned)g_text_w, (unsigned)g_text_h,
         (unsigned)g_text_x, (unsigned)g_text_y,
         (unsigned)g_text_total, (unsigned)g_text_bpp,
         (unsigned)(millis() - g_text_t0));
}

static int  g_pb_st = 0;
static int  g_pb_pos = 0;
static int  g_pb_dur = 0;
static int  g_pb_vol = -1;

static int      g_pb_pos_ms = -1;
static uint32_t g_pb_pos_tick = 0;

static int  g_pb_flags = 0;
static bool g_pb_valid = false;

static const char *find_key(const char *s, size_t len, const char *key, const char *from)
{
    if (from == NULL) from = s;
    const char *end = s + len;
    size_t klen = strlen(key);
    const char *q = from;
    while (q + klen <= end) {
        if (memcmp(q, key, klen) == 0) return q;
        q++;
    }
    return NULL;
}

static bool read_int(const char *s, size_t len, const char *key,
                     const char **next, int *out)
{
    const char *p = find_key(s, len, key, NULL);
    if (p == NULL) return false;
    p += strlen(key);
    const char *end = s + len;
    while (p < end && (*p == ' ' || *p == ':')) p++;
    bool neg = false;
    if (p < end && *p == '-') { neg = true; p++; }
    if (p >= end || *p < '0' || *p > '9') return false;
    int v = 0;
    while (p < end && *p >= '0' && *p <= '9') {
        v = v * 10 + (*p - '0');
        if (v > 1000000) break;
        p++;
    }
    *out = neg ? -v : v;
    if (next) *next = p;
    return true;
}

static void parse_playback(const char *s, size_t len)
{
    const char *cur = NULL;
    int st = 0, pos = 0, dur = 0;

    static bool s_warned = false;
    if (!read_int(s, len, "\"st\"", &cur, &st) ||
        !read_int(s, len, "\"pos\"", &cur, &pos) ||
        !read_int(s, len, "\"dur\"", &cur, &dur)) {
        if (!s_warned) {
            s_warned = true;
            char peek[41];
            size_t k = len < 40 ? len : 40;
            memcpy(peek, s, k);
            peek[k] = '\0';
            LOGV("[mrelay] 状态帧解析失败（%u 字节）：%.40s\n",
                 (unsigned)len, peek);
        }
        return;
    }

    g_pb_st  = st;
    g_pb_pos = pos;
    g_pb_dur = dur;

    int pos_ms = -1;
    if (!read_int(s, len, "\"posms\"", NULL, &pos_ms) || pos_ms < 0) {
        pos_ms = (pos >= 0) ? (pos * 1000 + 500) : -1;
    }
    g_pb_pos_ms   = pos_ms;
    g_pb_pos_tick = millis();
    int vol = -1;
    read_int(s, len, "\"vol\"", NULL, &vol);
    g_pb_vol = vol;

    int flags = g_pb_flags;
    read_int(s, len, "\"flags\"", NULL, &flags);
    g_pb_flags = flags;
    g_pb_valid = true;
    if (g_wait_new_state) {
        g_relay_off = false;
        g_wait_new_state = false;
        g_last_phone_rx_ms = millis();
        LOGI("[mrelay] 中继恢复 session=%lu st=%d flags=%d crc=%08lX\n",
             (unsigned long)g_session_id, st, flags, (unsigned long)g_cov_crc_ok);
    }
}

class MediaCmdCallbacks : public BLECharacteristicCallbacks {
public:
    void onWrite(BLECharacteristic *ch, uint16_t conn)
    {
        const uint8_t *p = ch->getData();
        size_t n = ch->getLength();
        if (p == NULL || n == 0) return;

        g_n_cmd_rx++;

        if (conn != CONN_NONE) {
            if (g_conn_pc != conn) {
                if (g_conn_pc != CONN_NONE) {
                    LOGV("[mrelay] 电脑槽位从 conn %u 改为 %u\n",
                         (unsigned)g_conn_pc, (unsigned)conn);
                }
                g_conn_pc = conn;
            }
        }

        uint8_t next = (uint8_t)((g_tx_head + 1) % TXQ_DEPTH);
        if (next == g_tx_tail) {
            g_n_cmd_drop++;
            return;
        }
        tx_item_t *it = &g_txq[g_tx_head];
        it->len = (uint8_t)(n > TXQ_ITEM_MAX ? TXQ_ITEM_MAX : n);
        memcpy(it->data, p, it->len);
        g_tx_head = next;
    }

#if defined(CONFIG_BLUEDROID_ENABLED)
    void onWrite(BLECharacteristic *ch, esp_ble_gatts_cb_param_t *param) override
    {
        onWrite(ch, param ? param->write.conn_id : CONN_NONE);
    }
#elif defined(CONFIG_NIMBLE_ENABLED)
    void onWrite(BLECharacteristic *ch, ble_gap_conn_desc *desc) override
    {
        onWrite(ch, desc ? desc->conn_handle : CONN_NONE);
    }
#endif
    void onWrite(BLECharacteristic *ch) override
    {
        onWrite(ch, CONN_NONE);
    }
};

static void state_on_frame(const uint8_t *p, size_t n)
{
    size_t len = n > MEDIA_STATE_MAX ? MEDIA_STATE_MAX : n;
    memcpy(g_state, (const char *)p, len);
    g_state_len = len;
    g_state_dirty = true;
    g_n_state_rx++;

    static bool s_first = false;
    if (!s_first) {
        s_first = true;
        LOGV("[mrelay] 收到首帧状态 JSON（%u 字节）\n", (unsigned)len);
    }

    parse_playback(g_state, len);
}

class MediaReportCallbacks : public BLECharacteristicCallbacks {
public:
    void onWrite(BLECharacteristic *ch, uint16_t conn)
    {
        const uint8_t *p = ch->getData();
        size_t n = ch->getLength();
        if (p == NULL || n == 0) return;

        if (conn != CONN_NONE) g_conn_phone = conn;

        // 停止后迟到的封面/文字分片不能恢复在线，等待有效状态帧。
        if (p[0] != MEDIA_OP_RELAY_OFF && !g_wait_new_state)
            g_last_phone_rx_ms = millis();

        if (p[0] == '{') {
            state_on_frame(p, n);
            return;
        }
        if (p[0] == MEDIA_OP_STATE) {
            if (n >= 2 && p[1] == '{') state_on_frame(p + 1, n - 1);
            return;
        }

        switch (p[0]) {
        case MEDIA_OP_COVER: {
            if (n < 2) return;
            switch (p[1]) {
            case 0x00: cover_on_start(p, n); break;
            case 0x01: cover_on_data(p, n);  break;
            case 0x02: cover_on_end(p, n);   break;
            default: break;
            }
            break;
        }
        case MEDIA_OP_TEXT: {
            if (n < 2) return;
            switch (p[1]) {
            case 0x00: text_on_start(p, n); break;
            case 0x01: text_on_data(p, n);  break;
            case 0x02: text_on_end(p, n);   break;
            default: break;
            }
            break;
        }
        case MEDIA_OP_RELAY_OFF:

            g_wait_new_state = true;
            g_last_phone_rx_ms = 0;
            g_pb_st = 0;
            ++g_session_id;
            g_relay_off_ms = millis();
            g_relay_off = true;
            LOGI("[mrelay] 中继停止 0x83 session=%lu\n", (unsigned long)g_session_id);
            break;
        default:

            break;
        }
    }

#if defined(CONFIG_BLUEDROID_ENABLED)
    void onWrite(BLECharacteristic *ch, esp_ble_gatts_cb_param_t *param) override
    {
        onWrite(ch, param ? param->write.conn_id : CONN_NONE);
    }
#elif defined(CONFIG_NIMBLE_ENABLED)
    void onWrite(BLECharacteristic *ch, ble_gap_conn_desc *desc) override
    {
        onWrite(ch, desc ? desc->conn_handle : CONN_NONE);
    }
#endif
    void onWrite(BLECharacteristic *ch) override
    {
        onWrite(ch, CONN_NONE);
    }
};

class MediaSubscribeTracker : public BLECharacteristicCallbacks {
public:
    explicit MediaSubscribeTracker(bool for_phone) : m_for_phone(for_phone) {}

#if defined(CONFIG_NIMBLE_ENABLED)
    void onSubscribe(BLECharacteristic *ch, ble_gap_conn_desc *desc, uint16_t subValue) override
    {
        if (desc == NULL) return;
        uint16_t conn = desc->conn_handle;
        bool on = (subValue != 0);

        if (m_for_phone) {
            g_conn_phone = on ? conn : (g_conn_phone == conn ? CONN_NONE : g_conn_phone);
        } else {
            g_conn_pc = on ? conn : (g_conn_pc == conn ? CONN_NONE : g_conn_pc);
        }

        LOGV("[mrelay] %s %s订阅 conn=%u（sub=0x%02X）\n",
             m_for_phone ? "手机" : "电脑",
             on ? "" : "取消", (unsigned)conn, (unsigned)subValue);
        (void)ch;

        if (!m_for_phone && on && g_state_len > 0) {
            g_state_dirty = true;
        }

        if (m_for_phone && on) {
            g_caps_dirty = true;
        }
    }
#endif

private:
    bool m_for_phone;
};

bool media_relay_attach(BLEServer *server)
{
    if (server == NULL) return false;
    if (g_ready) return true;

    BLEService *svc = server->createService(MEDIA_SERVICE_UUID);
    if (svc == NULL) {
        LOGELN("[mrelay] 创建 FFF0 服务失败，媒体通道不可用（电量不受影响）");
        return false;
    }

    g_ch_cmd = svc->createCharacteristic(MEDIA_CHAR_CMD_UUID,
                                         BLECharacteristic::PROPERTY_WRITE);
    g_ch_cmd->setCallbacks(new MediaCmdCallbacks());

    g_ch_event = svc->createCharacteristic(MEDIA_CHAR_EVENT_UUID,
                                           BLECharacteristic::PROPERTY_NOTIFY);
    g_ch_event->addDescriptor(new BLE2902());
    g_ch_event->setCallbacks(new MediaSubscribeTracker(true));

    g_ch_report = svc->createCharacteristic(MEDIA_CHAR_REPORT_UUID,
                                            BLECharacteristic::PROPERTY_WRITE_NR |
                                            BLECharacteristic::PROPERTY_WRITE);
    g_ch_report->setCallbacks(new MediaReportCallbacks());

    g_ch_state = svc->createCharacteristic(MEDIA_CHAR_STATE_UUID,
                                           BLECharacteristic::PROPERTY_NOTIFY);
    g_ch_state->addDescriptor(new BLE2902());
    g_ch_state->setCallbacks(new MediaSubscribeTracker(false));

    svc->start();

    g_ready = true;
    LOGILN("[mrelay] 媒体服务已就绪（FFF0 / CMD-EVENT-REPORT-STATE）");

    media_relay_reserve();
    return true;
}

void media_relay_on_connect(uint16_t conn_id)
{
    /* 对端订阅未就绪时不发缓存通知。 */

    LOGV("[mrelay] 连接建立 conn=%u（当前 %u 条链路）\n",
         (unsigned)conn_id,
         (unsigned)(BLEDevice::getServer() ? BLEDevice::getServer()->getConnectedCount() : 0));
}

void media_relay_on_disconnect(uint16_t conn_id)
{
    if (g_conn_phone == conn_id) {
        g_conn_phone = CONN_NONE;

        g_last_phone_rx_ms = 0;
        ++g_session_id; // 手机断链也是会话边界，不能继承旧壁纸锁。

        g_relay_off = false;

        cover_abort("手机断开");
        text_abort("手机断开");

        g_pb_st = 0;
    }
    if (g_conn_pc == conn_id) {
        g_conn_pc = CONN_NONE;
    }
    LOGV("[mrelay] 连接断开 conn=%u（剩 %u 条链路）\n",
         (unsigned)conn_id,
         (unsigned)(BLEDevice::getServer() ? BLEDevice::getServer()->getConnectedCount() : 0));
}

void media_relay_tick(void)
{
    if (!g_ready) return;

    if (g_text_due_ms != 0) {
        const uint32_t due = g_text_due_ms;
        const int32_t late = (int32_t)(millis() - due);
        if (late >= 0) {
            g_text_crc_ok  = g_text_due_crc;
            g_text_due_ms  = 0;
            g_text_due_crc = 0;

            if (late > 10 && (int32_t)(due - g_text_ready_ms) > 0) {
                LOGV("[mrelay] 预存放行迟了 %ld ms（主循环被推屏/BLE 占住）\n",
                     (long)late);
            }
        }
    }

    if (g_caps_dirty) {
        const uint8_t caps = MEDIA_CAP_TEXT_HOLD | MEDIA_CAP_TEXT_DEADLINE;
        const uint8_t f[3] = { MEDIA_OP_CAPS, 0x00, caps };
        if (send_to(g_ch_event, g_conn_phone, f, sizeof(f))) {
            g_caps_dirty = false;
            g_caps_sent_ms = millis();
            LOGV("[mrelay] 能力通告 caps=0x%02X（文字预存 + 截止时刻自 START 起算）\n",
                 (unsigned)caps);
        }
    }

    while (g_tx_tail != g_tx_head) {
        tx_item_t *it = &g_txq[g_tx_tail];

        bool ok = send_to(g_ch_event, g_conn_phone, it->data, it->len);
        if (ok) {
            g_n_cmd_fwd++;
            LOGV("[mrelay] CMD 0x%02X -> 手机（%u 字节）\n",
                 (unsigned)it->data[0], (unsigned)it->len);
        } else {
            g_n_cmd_drop++;
        }
        g_tx_tail = (uint8_t)((g_tx_tail + 1) % TXQ_DEPTH);
    }

    if (g_state_dirty && g_state_len > 0) {
        if (send_to(g_ch_state, g_conn_pc, (const uint8_t *)g_state, g_state_len)) {
            g_state_dirty = false;
            g_n_state_fwd++;

            if (millis() - g_state_log_ms >= 10000UL) {
                g_state_log_ms = millis();
                LOGV("[mrelay] 状态 %u 字节 -> 电脑（累计 %lu 帧）\n",
                     (unsigned)g_state_len, (unsigned long)g_n_state_fwd);
            }
        }
    }

    if (g_cov_open && millis() - g_cov_last_ms > MEDIA_COVER_TIMEOUT_MS) {
        cover_abort("超时");
    }

    if (g_text_open && millis() - g_text_last_ms > MEDIA_COVER_TIMEOUT_MS) {
        text_abort("超时");
    }

    if (g_art_want && g_art_want_left > 0 && (int32_t)(millis() - g_art_retry_at) >= 0) {
        const uint8_t req[2] = { MEDIA_OP_RESEND_ART, 0x00 };
        if (send_to(g_ch_event, g_conn_phone, req, sizeof(req))) {
            g_art_want = false;
            g_art_want_left = 0;
            LOGVLN("[mrelay] 已请手机重发封面/文字");
        } else {
            g_art_want_left--;
            g_art_retry_at = millis() + 3000UL;
            if (g_art_want_left == 0) {
                g_art_want = false;
                LOGELN("[mrelay] 请手机重发失败（手机不在线？），放弃本次重试");
            }
        }
    }

    static uint32_t s_stat_ms = 0;
    if (millis() - s_stat_ms >= 60000UL) {
        s_stat_ms = millis();
        char buf[128];
        media_relay_stats(buf, sizeof(buf));
        LOGV("[mrelay] %s\n", buf);
    }
}

const char *media_relay_state(size_t *len)
{
    if (len) *len = g_state_len;
    return g_state_len > 0 ? g_state : NULL;
}

const uint8_t *media_relay_cover(size_t *len, uint16_t *w, uint16_t *h)
{
    if (g_cov_crc_ok == 0 || g_cov_ready == NULL) {
        if (len) *len = 0;
        if (w) *w = 0;
        if (h) *h = 0;
        return NULL;
    }
    if (len) *len = g_cov_total;
    if (w) *w = g_cov_w;
    if (h) *h = g_cov_h;
    return g_cov_ready;
}

uint32_t media_relay_cover_crc(void)
{
    return g_cov_crc_ok;
}

bool media_relay_playback(int *st, int *pos, int *dur, int *vol)
{
    if (st)   *st   = g_pb_st;
    if (pos)  *pos  = g_pb_pos;
    if (dur)  *dur  = g_pb_dur;
    if (vol)  *vol  = g_pb_vol;
    return g_pb_valid;
}

bool media_relay_progress(int *pos_ms, int *dur_ms, uint32_t *rx_ms)
{
    if (!g_pb_valid || g_pb_pos_ms < 0) return false;
    if (pos_ms) *pos_ms = g_pb_pos_ms;
    if (dur_ms) *dur_ms = (g_pb_dur > 0) ? (g_pb_dur * 1000) : 0;
    if (rx_ms)  *rx_ms  = g_pb_pos_tick;
    return true;
}

bool media_relay_phone_alive(uint32_t timeout_ms)
{

    if (g_last_phone_rx_ms == 0) return false;
    return (uint32_t)(millis() - g_last_phone_rx_ms) < timeout_ms;
}

bool media_relay_any_link(void)
{
    BLEServer *s = BLEDevice::getServer();
    return s != NULL && s->getConnectedCount() > 0;
}

const uint8_t *media_relay_text(size_t *len, uint16_t *x, uint16_t *y,
                               uint16_t *w, uint16_t *h, uint8_t *bpp,
                               const uint16_t **pal)
{
    if (g_text_crc_ok == 0 || g_text_ready == NULL) {
        if (len) *len = 0;
        if (x) *x = 0;
        if (y) *y = 0;
        if (w) *w = 0;
        if (h) *h = 0;
        if (bpp) *bpp = 0;
        if (pal) *pal = NULL;
        return NULL;
    }
    if (len) *len = g_text_total;
    if (x) *x = g_text_x;
    if (y) *y = g_text_y;
    if (w) *w = g_text_w;
    if (h) *h = g_text_h;
    if (bpp) *bpp = g_text_bpp;
    if (pal) *pal = g_text_pal;
    return g_text_ready;
}

uint32_t media_relay_text_crc(void)
{
    return g_text_crc_ok;
}

bool media_relay_has_text(void)
{
    return g_text_crc_ok != 0 && g_text_ready != NULL;
}

bool media_relay_send_cmd(uint8_t opcode)
{
    if (!g_ready) return false;

    const uint8_t f[2] = { opcode, 0x00 };
    if (send_to(g_ch_event, g_conn_phone, f, sizeof(f))) {
        LOGV("[mrelay] 按键 -> 手机: CMD 0x%02X\n", (unsigned)opcode);
        return true;
    }
    LOGV("[mrelay] 按键命令 0x%02X 未发出（手机不在线？）\n", (unsigned)opcode);
    return false;
}

bool media_relay_take_relay_off(void)
{
    if (!g_relay_off) return false;
    g_relay_off = false;

    if (g_relay_off_ms != 0 &&
        (uint32_t)(millis() - g_relay_off_ms) > RELAY_OFF_TTL_MS) {
        return false;
    }
    return true;
}

bool media_relay_no_content(void)
{

    if (!g_pb_valid) return false;
    return (g_pb_flags & MEDIA_FLAG_NO_SESSION) != 0;
}

void media_relay_stats(char *buf, size_t len)
{
    if (buf == NULL || len == 0) return;

    char ph[8], pc[8];
    if (g_conn_phone == CONN_NONE) snprintf(ph, sizeof(ph), "--");
    else snprintf(ph, sizeof(ph), "%u", (unsigned)g_conn_phone);
    if (g_conn_pc == CONN_NONE) snprintf(pc, sizeof(pc), "--");
    else snprintf(pc, sizeof(pc), "%u", (unsigned)g_conn_pc);

    snprintf(buf, len,
             "phone=%s pc=%s cmd=%lu/%lu/%lu state=%lu/%lu cover=%lu/%lu",
             ph, pc,
             (unsigned long)g_n_cmd_rx, (unsigned long)g_n_cmd_fwd,
             (unsigned long)g_n_cmd_drop,
             (unsigned long)g_n_state_rx, (unsigned long)g_n_state_fwd,
             (unsigned long)g_n_cover_ok, (unsigned long)g_n_cover_fail);
}
