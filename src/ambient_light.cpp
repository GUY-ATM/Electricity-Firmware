#include "ambient_light.h"
#include "fw_log.h"

#include <math.h>
#include <string.h>

#include <esp_err.h>
#include "driver/rmt_tx.h"

#define AMB_RMT_RES_HZ          (40 * 1000 * 1000)
#define AMB_T0H_TICK            14
#define AMB_T0L_TICK            36
#define AMB_T1H_TICK            34
#define AMB_T1L_TICK            16

#define AMB_MEM_BLOCK_SYMBOLS   192

typedef struct { float r, g, b; } rgb_f;

static bool s_ready = false;
static rmt_channel_handle_t s_rmt = NULL;
static rmt_encoder_handle_t s_enc = NULL;

static rgb_f s_target[AMB_COUNT];
static rgb_f s_cur[AMB_COUNT];

static float s_gain = 0.0f;
static bool  s_on = false;

static int s_bright_pct = AMB_BRIGHT_PCT;

static float s_bright = 0.0f;

static float s_duty = 0.0f;

static float    s_flow_amp = (float)AMB_FLOW_AMP_DEF * 0.01f;
static uint32_t s_flow_ms  = (uint32_t)AMB_FLOW_MS_DEF;
static float    s_hue_rad  = (float)AMB_HUE_DEG_DEF * 0.0174533f;
static bool     s_reverse  = (AMB_REVERSE_DEF != 0);

static bool s_off_done = true;

static uint32_t s_last_ms = 0;
static uint32_t s_last_tx_ms = 0;

static uint8_t s_gamma[256];

static uint8_t s_last_out[AMB_COUNT][3];

static float amb_pct_to_duty(int pct)
{
    if (pct <= 0) return 0.0f;
    if (pct >= 100) return AMB_DUTY_MAX;
    return AMB_DUTY_MAX * powf((float)pct * 0.01f, AMB_DUTY_GAMMA);
}

static uint32_t s_tx_ok = 0;
static uint32_t s_tx_fail = 0;
static bool     s_tx_first_done = false;

static uint32_t s_bkt[3][12][4];

static inline int imax3(int a, int b, int c) { int m = a > b ? a : b; return m > c ? m : c; }
static inline int imin3(int a, int b, int c) { int m = a < b ? a : b; return m < c ? m : c; }
static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
static inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }

static inline void rgb565_to_888(uint16_t p, int *r, int *g, int *b)
{
    int r5 = (p >> 11) & 0x1F;
    int g6 = (p >> 5) & 0x3F;
    int b5 = p & 0x1F;
    *r = (r5 << 3) | (r5 >> 2);
    *g = (g6 << 2) | (g6 >> 4);
    *b = (b5 << 3) | (b5 >> 2);
}

static void build_gamma(void)
{
    for (int i = 0; i < 256; i++) {
        float v = powf((float)i / 255.0f, 2.2f) * 255.0f + 0.5f;
        s_gamma[i] = (uint8_t)(v > 255.0f ? 255.0f : v);
    }
}

static bool amb_transmit(const uint8_t rgb[AMB_COUNT][3], uint32_t now_ms);

#if AMB_SELFTEST

static int8_t   s_st_step = 0;
static uint32_t s_st_ms   = 0;

static bool amb_selftest(uint32_t now)
{
    if (s_st_step < 0) return false;

    const uint32_t hold = (s_st_step <= 5) ? 300 : 1200;
    if (s_st_ms != 0 && (uint32_t)(now - s_st_ms) < hold) return true;

    if (rmt_tx_wait_all_done(s_rmt, 0) != ESP_OK) return true;

    if (s_st_step > 6) {
        uint8_t off[AMB_COUNT][3] = {};
        amb_transmit(off, now);
        s_st_step = -1;
        LOGVLN("[amb] 自检结束");
        return true;
    }

    uint8_t buf[AMB_COUNT][3] = {};
    if (s_st_step <= 5) {

        buf[s_st_step][0] = 110;
        buf[s_st_step][1] = 110;
        buf[s_st_step][2] = 110;
        LOGV("[amb] 自检：点亮灯 %d\n", (int)s_st_step);
    } else {
        for (int i = 0; i < AMB_COUNT; i++) {
            buf[i][0] = 80;
            buf[i][1] = 80;
            buf[i][2] = 80;
        }
        LOGVLN("[amb] 自检：全亮");
    }
    amb_transmit(buf, now);

    s_st_ms = (now == 0) ? 1 : now;
    s_st_step++;
    return true;
}
#endif

void ambient_light_begin(void)
{
    build_gamma();

    for (int i = 0; i < AMB_COUNT; i++) {
        s_target[i].r = 255.0f;
        s_target[i].g = 216.0f;
        s_target[i].b = 168.0f;
        s_cur[i] = s_target[i];
    }

    rmt_tx_channel_config_t ccfg = {};
    ccfg.gpio_num = (gpio_num_t)AMB_GPIO;
    ccfg.clk_src = RMT_CLK_SRC_DEFAULT;
    ccfg.resolution_hz = AMB_RMT_RES_HZ;
    ccfg.mem_block_symbols = AMB_MEM_BLOCK_SYMBOLS;
    ccfg.trans_queue_depth = 2;
    ccfg.flags.invert_out = 0;
    ccfg.flags.with_dma = 0;

    esp_err_t err = rmt_new_tx_channel(&ccfg, &s_rmt);
    if (err != ESP_OK) {

        LOGE("[amb] 4 块内存创建失败 err=%d，回退 48（可能轻微闪烁）\n", (int)err);
        ccfg.mem_block_symbols = 48;
        err = rmt_new_tx_channel(&ccfg, &s_rmt);
    }
    if (err != ESP_OK) {
        LOGE("[amb] RMT 通道创建失败 err=%d，氛围灯不可用\n", (int)err);
        s_rmt = NULL;
        return;
    }

    rmt_bytes_encoder_config_t ecfg = {};
    ecfg.bit0.level0 = 1;
    ecfg.bit0.duration0 = AMB_T0H_TICK;
    ecfg.bit0.level1 = 0;
    ecfg.bit0.duration1 = AMB_T0L_TICK;
    ecfg.bit1.level0 = 1;
    ecfg.bit1.duration0 = AMB_T1H_TICK;
    ecfg.bit1.level1 = 0;
    ecfg.bit1.duration1 = AMB_T1L_TICK;
    ecfg.flags.msb_first = 1;

    err = rmt_new_bytes_encoder(&ecfg, &s_enc);
    if (err != ESP_OK) {
        LOGE("[amb] RMT 编码器创建失败 err=%d，氛围灯不可用\n", (int)err);
        rmt_del_channel(s_rmt);
        s_rmt = NULL;
        return;
    }

    err = rmt_enable(s_rmt);
    if (err != ESP_OK) {
        LOGE("[amb] RMT 使能失败 err=%d，氛围灯不可用\n", (int)err);
        return;
    }

    s_last_ms = millis();
    s_last_tx_ms = s_last_ms;

    s_duty = amb_pct_to_duty(s_bright_pct);
    s_bright = s_duty;
    s_ready = true;
    LOGI("[amb] 就绪：GPIO%d，%d 颗，40MHz RMT\n", AMB_GPIO, AMB_COUNT);
}

/* RMT 空闲后才发送；异步发送缓冲须为静态。 */

static uint8_t s_tx_buf[AMB_COUNT * 3];

static bool amb_transmit(const uint8_t rgb[AMB_COUNT][3], uint32_t now_ms)
{
    for (int i = 0; i < AMB_COUNT; i++) {
        int src = s_reverse ? (AMB_COUNT - 1 - i) : i;
        s_tx_buf[i * 3 + 0] = rgb[src][1];
        s_tx_buf[i * 3 + 1] = rgb[src][0];
        s_tx_buf[i * 3 + 2] = rgb[src][2];
    }

    rmt_transmit_config_t tx = {};
    tx.loop_count = 0;
    tx.flags.eot_level = 0;
    tx.flags.queue_nonblocking = 0;

    esp_err_t err = rmt_transmit(s_rmt, s_enc, s_tx_buf, sizeof(s_tx_buf), &tx);
    if (err != ESP_OK) {

        s_tx_fail++;
        if (s_tx_fail == 1) {
            LOGV("[amb] rmt_transmit 失败 err=%d(%s)\n",
                 (int)err, esp_err_to_name(err));
        }
        return false;
    }
    s_tx_ok++;
    s_last_tx_ms = now_ms;
    memcpy(s_last_out, rgb, sizeof(s_last_out));

    if (!s_tx_first_done) {
        s_tx_first_done = true;
        LOGV("[amb] 首帧已发出 GPIO%d：led0 R%u G%u B%u ... led%d R%u G%u B%u\n",
             AMB_GPIO,
             s_last_out[0][0], s_last_out[0][1], s_last_out[0][2],
             AMB_COUNT - 1,
             s_last_out[AMB_COUNT - 1][0], s_last_out[AMB_COUNT - 1][1],
             s_last_out[AMB_COUNT - 1][2]);
    }
    return true;
}

static void polish_color(float r, float g, float b, rgb_f *out)
{
    int R = (int)clampf(r + 0.5f, 0.0f, 255.0f);
    int G = (int)clampf(g + 0.5f, 0.0f, 255.0f);
    int B = (int)clampf(b + 0.5f, 0.0f, 255.0f);

    int mx = imax3(R, G, B);
    if (mx <= 4) {
        out->r = out->g = out->b = -1.0f;
        return;
    }
    const float k = 1.0f + AMB_SAT_BOOST;
    float nr = (float)mx - ((float)mx - (float)R) * k;
    float ng = (float)mx - ((float)mx - (float)G) * k;
    float nb = (float)mx - ((float)mx - (float)B) * k;
    nr = clampf(nr, 0.0f, 255.0f);
    ng = clampf(ng, 0.0f, 255.0f);
    nb = clampf(nb, 0.0f, 255.0f);

    float nmx = nr > ng ? nr : ng;
    if (nb > nmx) nmx = nb;
    float scale = (AMB_VALUE_NORM * 255.0f) / nmx;
    out->r = clampf(nr * scale, 0.0f, 255.0f);
    out->g = clampf(ng * scale, 0.0f, 255.0f);
    out->b = clampf(nb * scale, 0.0f, 255.0f);
}

void ambient_light_feed_cover(const uint16_t *px, int w, int h)
{
    if (px == NULL || w < 8 || h < 8) return;

    memset(s_bkt, 0, sizeof(s_bkt));

    const int cx = w / 2;
    const int cy = h / 2;

    int R = (w < h ? w : h) / 2 - 3;
    if (R < 4) return;

    const int lim = R * 92 / 100;
    const int lim2 = lim * lim;
    const int seg_edge = R / 3;

    for (int y = cy - R; y <= cy + R; y += AMB_SAMPLE_STEP) {
        if (y < 0 || y >= h) continue;
        for (int x = cx - R; x <= cx + R; x += AMB_SAMPLE_STEP) {
            if (x < 0 || x >= w) continue;
            const int dx = x - cx;
            const int dy = y - cy;
            if (dx * dx + dy * dy > lim2) continue;

            int r, g, b;
            rgb565_to_888(px[(size_t)y * (size_t)w + (size_t)x], &r, &g, &b);

            const int mx = imax3(r, g, b);
            const int mn = imin3(r, g, b);
            const int d = mx - mn;

            if (mx < 26) continue;
            if (d == 0) continue;

            int hue;
            if (mx == r)      { hue = (60 * (g - b)) / d; if (hue < 0) hue += 360; }
            else if (mx == g) { hue = (60 * (b - r)) / d + 120; }
            else              { hue = (60 * (r - g)) / d + 240; }

            const int bucket = (hue / 30) % 12;

            int seg;
            if (dx < -seg_edge)      seg = 0;
            else if (dx > seg_edge)  seg = 2;
            else                     seg = 1;

            const uint32_t wgt = (uint32_t)((d * mx) / 255) + 1;

            s_bkt[seg][bucket][0] += (uint32_t)r * wgt;
            s_bkt[seg][bucket][1] += (uint32_t)g * wgt;
            s_bkt[seg][bucket][2] += (uint32_t)b * wgt;
            s_bkt[seg][bucket][3] += wgt;
        }
    }

    rgb_f col[3];
    for (int seg = 0; seg < 3; seg++) {
        uint32_t best = 0;
        int bk = -1;
        for (int k = 0; k < 12; k++) {
            if (s_bkt[seg][k][3] > best) { best = s_bkt[seg][k][3]; bk = k; }
        }
        if (bk < 0 || best < 300) {
            col[seg].r = col[seg].g = col[seg].b = -1.0f;
            continue;
        }
        polish_color((float)s_bkt[seg][bk][0] / (float)best,
                     (float)s_bkt[seg][bk][1] / (float)best,
                     (float)s_bkt[seg][bk][2] / (float)best,
                     &col[seg]);
    }

    if (col[0].r < 0 && col[1].r < 0 && col[2].r < 0) {
        for (int i = 0; i < AMB_COUNT; i++) {
            s_target[i].r = 255.0f;
            s_target[i].g = 216.0f;
            s_target[i].b = 168.0f;
        }
        return;
    }
    if (col[0].r < 0) col[0] = (col[1].r >= 0) ? col[1] : col[2];
    if (col[2].r < 0) col[2] = (col[1].r >= 0) ? col[1] : col[0];
    if (col[1].r < 0) col[1] = col[0];

    for (int i = 0; i < AMB_COUNT; i++) {
        const float t = (float)i / (float)(AMB_COUNT - 1);
        rgb_f c;
        if (t <= 0.5f) {
            const float u = t * 2.0f;
            c.r = lerpf(col[0].r, col[1].r, u);
            c.g = lerpf(col[0].g, col[1].g, u);
            c.b = lerpf(col[0].b, col[1].b, u);
        } else {
            const float u = (t - 0.5f) * 2.0f;
            c.r = lerpf(col[1].r, col[2].r, u);
            c.g = lerpf(col[1].g, col[2].g, u);
            c.b = lerpf(col[1].b, col[2].b, u);
        }
        s_target[i] = c;
    }
}

#if AMB_BOOTCHECK && !AMB_SELFTEST

static uint32_t s_boot_ms = 0;
static bool     s_boot_done = false;
#endif

void ambient_light_tick(bool on)
{
    if (!s_ready) return;

    const uint32_t now = millis();

#if AMB_SELFTEST

    if (amb_selftest(now)) {
        s_last_ms = now;
        return;
    }
#endif

#if AMB_BOOTCHECK && !AMB_SELFTEST

    if (!s_boot_done) {
        if (s_boot_ms == 0) s_boot_ms = (now == 0) ? 1 : now;
        const bool in_win = (uint32_t)(now - s_boot_ms) < AMB_BOOTCHECK_MS;

        if ((uint32_t)(now - s_last_tx_ms) >= AMB_MIN_GAP_MS &&
            rmt_tx_wait_all_done(s_rmt, 0) == ESP_OK) {
            uint8_t w[AMB_COUNT][3] = {};
            if (in_win) {

                for (int i = 0; i < AMB_COUNT; i++) {
                    w[i][0] = 84; w[i][1] = 66; w[i][2] = 50;
                }
            }
            if (amb_transmit(w, now) && !in_win) s_boot_done = true;
        }
        s_last_ms = now;
        if (!s_boot_done) return;
    }
#endif

#if AMB_DEBUG

    static uint32_t s_dbg_ms = 0;
    static bool     s_dbg_live = false;
    if (on || s_gain > 0.0f) {
        s_dbg_live = true;
        if ((uint32_t)(now - s_dbg_ms) >= 2000) {
            s_dbg_ms = now;

            LOGV("[amb] on=%d gain=%d/1000 pct=%d%% duty=%d/1000 ok=%lu fail=%lu led0=%u,%u,%u\n",
                 (int)on, (int)(s_gain * 1000.0f), s_bright_pct,
                 (int)(s_bright * 1000.0f),
                 (unsigned long)s_tx_ok, (unsigned long)s_tx_fail,
                 s_last_out[0][0], s_last_out[0][1], s_last_out[0][2]);
        }
    } else if (s_dbg_live) {

        s_dbg_live = false;
        s_dbg_ms   = now;
        LOGV("[amb] 全灭，后续不再输出统计（等用户再次开启）\n");
    }
#endif

    uint32_t dt = now - s_last_ms;
    s_last_ms = now;
    if (dt > 250) dt = 250;

    const float target = on ? 1.0f : 0.0f;
    if (s_gain != target) {
        const float rate = 1.0f / (float)(on ? AMB_FADE_IN_MS : AMB_FADE_OUT_MS);
        if (s_gain < target) {
            s_gain += rate * (float)dt;
            if (s_gain > 1.0f) s_gain = 1.0f;
        } else {
            s_gain -= rate * (float)dt;
            if (s_gain < 0.0f) s_gain = 0.0f;
        }
    }
    if (on && !s_on) s_off_done = false;
    s_on = on;

    {

        const float btarget = s_duty;
        if (s_bright != btarget) {
            const float step = (float)dt / (float)AMB_BRIGHT_FADE_MS;
            if (s_bright < btarget) {
                s_bright += step;
                if (s_bright > btarget) s_bright = btarget;
            } else {
                s_bright -= step;
                if (s_bright < btarget) s_bright = btarget;
            }
        }
    }

    if (s_gain <= 0.0f && s_off_done) return;

    if (s_bright_pct <= 0 && s_bright <= 0.0f) {
        if (s_off_done) return;
        if ((uint32_t)(now - s_last_tx_ms) < AMB_MIN_GAP_MS) return;
        if (rmt_tx_wait_all_done(s_rmt, 0) != ESP_OK) return;
        uint8_t off[AMB_COUNT][3] = {};
        if (amb_transmit(off, now)) s_off_done = true;
        return;
    }

    if ((uint32_t)(now - s_last_tx_ms) < AMB_MIN_GAP_MS) return;
    if (rmt_tx_wait_all_done(s_rmt, 0) != ESP_OK) {

        static uint16_t s_busy = 0;
        if (++s_busy == 500) {
            LOGELN("[amb] 警告：RMT 长时间未完成，发送已卡住");
        }
        return;
    }

    for (int i = 0; i < AMB_COUNT; i++) {
        s_cur[i].r += (s_target[i].r - s_cur[i].r) * AMB_SLEW;
        s_cur[i].g += (s_target[i].g - s_cur[i].g) * AMB_SLEW;
        s_cur[i].b += (s_target[i].b - s_cur[i].b) * AMB_SLEW;
    }

    float breathe = 1.0f;
    if (AMB_BREATHE_AMP > 0.0f) {
        const float ph = (float)(now % AMB_BREATHE_MS) / (float)AMB_BREATHE_MS;
        breathe = 1.0f + AMB_BREATHE_AMP * sinf(ph * 6.2831853f);
    }

    const float bright = s_bright * s_gain * breathe;

    const uint32_t flow_ms = (s_flow_ms >= (uint32_t)AMB_FLOW_MS_MIN) ? s_flow_ms
                                                                      : (uint32_t)AMB_FLOW_MS_DEF;
    const float flow_ph = (float)(now % flow_ms) * (6.2831853f / (float)flow_ms);
    const float flow_dphi = 6.2831853f / AMB_FLOW_SPAN;
    float flow[AMB_COUNT];
    for (int i = 0; i < AMB_COUNT; i++) {
        flow[i] = sinf(flow_ph - flow_dphi * (float)i);
    }

    const float HUE_RAD = s_hue_rad;
    const float INV3 = 0.5773503f;
    float lin[AMB_COUNT][3];
    for (int i = 0; i < AMB_COUNT; i++) {
        float r = s_cur[i].r, g = s_cur[i].g, b = s_cur[i].b;
        const float th = HUE_RAD * sinf(flow_ph - flow_dphi * (float)i + AMB_HUE_LEAD);
        if (th != 0.0f) {
            const float dr = (b - g) * INV3 * th;
            const float dg = (r - b) * INV3 * th;
            const float db = (g - r) * INV3 * th;
            r += dr; g += dg; b += db;
        }
        const int vr = (int)clampf(r + 0.5f, 0.0f, 255.0f);
        const int vg = (int)clampf(g + 0.5f, 0.0f, 255.0f);
        const int vb = (int)clampf(b + 0.5f, 0.0f, 255.0f);
        lin[i][0] = (float)s_gamma[vr] * (1.0f / 255.0f);
        lin[i][1] = (float)s_gamma[vg] * (1.0f / 255.0f);
        lin[i][2] = (float)s_gamma[vb] * (1.0f / 255.0f);
    }

    float bri[AMB_COUNT];
    for (int i = 0; i < AMB_COUNT; i++) {
        bri[i] = bright * (1.0f + s_flow_amp * flow[i]);
        if (bri[i] < 0.0f) bri[i] = 0.0f;
    }

    float sum_ma = 0.0f;
    for (int i = 0; i < AMB_COUNT; i++) {
        sum_ma += (lin[i][0] + lin[i][1] + lin[i][2]) * bri[i] * 12.0f;
    }
    float budget_k = 1.0f;
    if (sum_ma > AMB_MA_BUDGET) budget_k = AMB_MA_BUDGET / sum_ma;

    uint8_t out[AMB_COUNT][3];
    bool any = false;
    for (int i = 0; i < AMB_COUNT; i++) {
        const float scale = bri[i] * budget_k * 255.0f;
        for (int ch = 0; ch < 3; ch++) {
            out[i][ch] = (uint8_t)clampf(lin[i][ch] * scale + 0.5f, 0.0f, 255.0f);
            if (out[i][ch]) any = true;
        }
    }

    if (!amb_transmit(out, now)) return;

    /* 全黑帧发送成功后才标记完成。 */

    if (!any && s_gain <= 0.0f) s_off_done = true;
}

void ambient_light_set_bright(int pct)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    if (pct == s_bright_pct) return;

    s_bright_pct = pct;
    s_duty = amb_pct_to_duty(pct);

    if (s_gain <= 0.0f) s_bright = s_duty;

    if (pct > 0) s_off_done = false;

    LOGV("[amb] 亮度: 滑块 %d%% → 占空比 %.0f%%\n",
         s_bright_pct, (double)(s_duty * 100.0f));
}

int ambient_light_get_bright(void)
{
    return s_bright_pct;
}

void ambient_light_set_flow_amp(int pct)
{
    if (pct < AMB_FLOW_AMP_MIN) pct = AMB_FLOW_AMP_MIN;
    if (pct > AMB_FLOW_AMP_MAX) pct = AMB_FLOW_AMP_MAX;
    s_flow_amp = (float)pct * 0.01f;
}

int ambient_light_get_flow_amp(void)
{

    int v = (int)(s_flow_amp * 100.0f + 0.5f);
    return v;
}

void ambient_light_set_flow_ms(int ms)
{
    if (ms < AMB_FLOW_MS_MIN) ms = AMB_FLOW_MS_MIN;
    if (ms > AMB_FLOW_MS_MAX) ms = AMB_FLOW_MS_MAX;
    s_flow_ms = (uint32_t)ms;
}

int ambient_light_get_flow_ms(void)
{
    return (int)s_flow_ms;
}

void ambient_light_set_hue_deg(int deg)
{
    if (deg < AMB_HUE_DEG_MIN) deg = AMB_HUE_DEG_MIN;
    if (deg > AMB_HUE_DEG_MAX) deg = AMB_HUE_DEG_MAX;
    s_hue_rad = (float)deg * 0.0174533f;
}

int ambient_light_get_hue_deg(void)
{
    return (int)(s_hue_rad / 0.0174533f + 0.5f);
}

void ambient_light_set_reverse(bool rev)
{
    s_reverse = rev;
}

bool ambient_light_get_reverse(void)
{
    return s_reverse;
}

void ambient_light_debug_print(void)
{
    if (!s_ready) { LOGELN("[amb] 未初始化"); return; }
    float ma = 0.0f;
    for (int i = 0; i < AMB_COUNT; i++) {
        LOGV("[amb] led%d = R%3u G%3u B%3u\n", i,
             s_last_out[i][0], s_last_out[i][1], s_last_out[i][2]);
    }
    for (int i = 0; i < AMB_COUNT; i++) {
        for (int ch = 0; ch < 3; ch++) ma += (float)s_last_out[i][ch] / 255.0f * 12.0f;
    }
    LOGV("[amb] 估算总电流 %.0f mA（预算 %.0f），gain=%.2f\n", ma, AMB_MA_BUDGET, s_gain);
}
