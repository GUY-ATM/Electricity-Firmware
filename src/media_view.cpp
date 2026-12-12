#include "media_view.h"
#include "fw_log.h"
#include "media_relay.h"
#include "player_arm.h"
#include "ambient_light.h"

#include <TFT_eSPI.h>
#include <TJpg_Decoder.h>
#include <esp_heap_caps.h>
#include <math.h>

extern TFT_eSPI tft;

static_assert(PLAYER_ARM_X + PLAYER_ARM_W <= 148,
              "唱臂 bbox 超出 148 宽的画布");
static_assert(PLAYER_ARM_Y + PLAYER_ARM_H <= 148,
              "唱臂 bbox 超出 148 高的画布");
static_assert(MV_CANVAS_S == 148,
              "MV_CANVAS_S 是画布基准，唱臂资源按 148 生成");

static uint16_t *s_src = NULL;
static uint16_t *s_dst = NULL;

static float    s_angle = 0.0f;
static uint32_t s_next_ms = 0;
static uint32_t s_last_ms = 0;
static uint32_t s_cover_done_crc = 0;
static uint32_t s_text_done_crc  = 0;
static bool     s_entered = false;
static bool     s_has_cover = false;

static uint32_t s_cover_fail_crc = 0;
static uint32_t s_cover_fail_ms  = 0;
static uint8_t  s_cover_fail_n   = 0;

static uint32_t s_prof_us_sum = 0;
static uint32_t s_prof_window_ms = 0;
static uint16_t s_prof_n = 0;

static bool ensure_buffers(void)
{
    if (s_src != NULL && s_dst != NULL) return true;

    const size_t src_bytes = (size_t)MV_BOX * MV_BOX * 2;
    const size_t dst_bytes = (size_t)MV_CANVAS_S * MV_CANVAS_S * 2;

    s_src = (uint16_t *)heap_caps_malloc(src_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    s_dst = (uint16_t *)heap_caps_malloc(dst_bytes, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    const char *where = "内部 RAM";
    if (s_src == NULL || s_dst == NULL) {
        if (s_src == NULL) s_src = (uint16_t *)heap_caps_malloc(src_bytes, MALLOC_CAP_SPIRAM);
        if (s_dst == NULL) s_dst = (uint16_t *)heap_caps_malloc(dst_bytes, MALLOC_CAP_SPIRAM);
        where = "PSRAM";
    }
    if (s_src == NULL || s_dst == NULL) {
        if (s_src) { free(s_src); s_src = NULL; }
        if (s_dst) { free(s_dst); s_dst = NULL; }
        LOGE("[mview] 封面缓冲分配失败（需要 %u + %u 字节）\n",
             (unsigned)src_bytes, (unsigned)dst_bytes);
        return false;
    }
    LOGV("[mview] 封面缓冲 %u+%u 字节就绪（%s）\n",
         (unsigned)src_bytes, (unsigned)dst_bytes, where);

    return true;
}

static bool cover_cb(int16_t x, int16_t y, uint16_t w, uint16_t h, uint16_t *data)
{
    if (s_src == NULL || data == NULL) return false;
    if (y >= MV_BOX) return true;
    for (uint16_t row = 0; row < h; row++) {
        const int dy = y + row;
        if (dy < 0 || dy >= MV_BOX) continue;
        int dx = x;
        int cw = (int)w;
        if (dx < 0) { cw += dx; dx = 0; }
        if (dx + cw > MV_BOX) cw = MV_BOX - dx;
        if (cw <= 0) continue;
        memcpy(s_src + (size_t)dy * MV_BOX + dx,
               data + (size_t)row * w + (dx - x),
               (size_t)cw * 2);
    }
    return true;
}

static bool decode_cover(void)
{
    size_t len = 0;
    uint16_t w = 0, h = 0;
    const uint8_t *jpg = media_relay_cover(&len, &w, &h);
    if (jpg == NULL || len == 0) return false;
    if (!ensure_buffers()) return false;

    if (w != MV_BOX || h != MV_BOX) {
        LOGE("[mview] 封面 %ux%u 与布局 %ux%u 不符（App 侧应改 COVER_MAX_PX）\n",
             (unsigned)w, (unsigned)h, (unsigned)MV_BOX, (unsigned)MV_BOX);
    }

    memset(s_src, 0, (size_t)MV_BOX * MV_BOX * 2);

    TJpgDec.setCallback(cover_cb);
    TJpgDec.setJpgScale(1);

    TJpgDec.setSwapBytes(false);

    JRESULT r = TJpgDec.drawJpg(0, 0, jpg, (uint32_t)len);
    if (r != JDR_OK) {
        LOGE("[mview] 封面解码失败 JRESULT=%d（%u 字节）\n", (int)r, (unsigned)len);
        return false;
    }

    ambient_light_feed_cover(s_src, MV_BOX, MV_BOX);

    return true;
}

#define MV_CANVAS_C  ((MV_CANVAS_S - 1) * 0.5f)

#define MV_SRC_C     ((MV_BOX - 1) * 0.5f)

static float    s_disc_off  = 0.0f;
static uint16_t s_arm_fade  = 255;

static void render_disc(float deg, float cx_off)
{
    s_disc_off = cx_off;
    if (s_src == NULL || s_dst == NULL) return;

    const float cx = MV_CANVAS_C + cx_off;
    const float cy = MV_CANVAS_C;
    const float cs = MV_SRC_C;
    const float rad = deg * 3.14159265f / 180.0f;
    const float cosA = cosf(rad);

    const float sinA = -sinf(rad);
    const float disc2 = (float)MV_DISC_R * (float)MV_DISC_R;

    for (int y = 0; y < MV_CANVAS_S; y++) {
        const float dy = (float)y - cy;
        const float dy2 = dy * dy;

        float sx = cs - cx * cosA - dy * sinA;
        float sy = cs - cx * sinA + dy * cosA;
        uint16_t *drow = s_dst + (size_t)y * MV_CANVAS_S;

        for (int x = 0; x < MV_CANVAS_S; x++) {
            const float dx = (float)x - cx;
            if (dx * dx + dy2 <= disc2) {

                if (!s_has_cover) { drow[x] = MV_DISC_EMPTY; }
                else {
                    int ix = (int)(sx + 0.5f);
                    int iy = (int)(sy + 0.5f);
                    if (ix < 0) ix = 0; else if (ix >= MV_BOX) ix = MV_BOX - 1;
                    if (iy < 0) iy = 0; else if (iy >= MV_BOX) iy = MV_BOX - 1;
                    drow[x] = s_src[(size_t)iy * MV_BOX + ix];
                }
            }
            sx += cosA;
            sy += sinA;
        }
    }
}

static void composite_arm(uint16_t fade)
{
    s_arm_fade = fade;
    if (s_dst == NULL) return;

    const float c = MV_CANVAS_C;
    const float disc2 = (float)MV_DISC_R * (float)MV_DISC_R;

    for (int y = 0; y < PLAYER_ARM_H; y++) {
        const int cy = PLAYER_ARM_Y + y;
        if (cy < 0 || cy >= MV_CANVAS_S) continue;
        const float dy = (float)cy - c;
        const float dy2 = dy * dy;
        uint16_t *drow       = s_dst + (size_t)cy * MV_CANVAS_S;
        const uint16_t *srow = kArmArt   + (size_t)y * PLAYER_ARM_W;
        const uint8_t  *arow = kArmAlpha + (size_t)y * PLAYER_ARM_W;

        for (int i = 0; i < PLAYER_ARM_W; i++) {

            const uint32_t a = (fade >= 255) ? arow[i]
                                             : (((uint32_t)arow[i] * fade) >> 8);
            if (a == 0) continue;
            const int cx = PLAYER_ARM_X + i;
            if (cx < 0 || cx >= MV_CANVAS_S) continue;

            const uint16_t arm = srow[i];
            if (a >= 255) { drow[cx] = arm; continue; }

            const float dx = (float)cx - c;
            const uint16_t base = (dx * dx + dy2 <= disc2) ? drow[cx] : (uint16_t)MV_BG;
            const uint32_t ia = 255 - a;
            const uint32_t r = (((uint32_t)((arm  >> 11) & 0x1F) * a
                                 + (uint32_t)((base >> 11) & 0x1F) * ia) + 128) >> 8;
            const uint32_t g = (((uint32_t)((arm  >>  5) & 0x3F) * a
                                 + (uint32_t)((base >>  5) & 0x3F) * ia) + 128) >> 8;
            const uint32_t b = (((uint32_t)((arm       ) & 0x1F) * a
                                 + (uint32_t)((base       ) & 0x1F) * ia) + 128) >> 8;
            drow[cx] = (uint16_t)((r << 11) | (g << 5) | b);
        }
    }
}

static void push_canvas(void)
{
    tft.pushImage(MV_CANVAS_X, MV_CANVAS_Y, MV_CANVAS_S, MV_CANVAS_S, s_dst);
}

static void render_frame(void)
{
    const uint32_t t0 = micros();
    render_disc(s_angle, 0.0f);
    composite_arm(255);
    push_canvas();
    const uint32_t cost = micros() - t0;

    if (s_prof_n == 0) s_prof_window_ms = millis();
    s_prof_us_sum += cost;
    s_prof_n++;
    if (s_prof_n >= 300) {
        const uint32_t elapsed = millis() - s_prof_window_ms;
        const uint32_t fps = elapsed ? ((uint32_t)s_prof_n * 1000UL / elapsed) : 0;
        if (fps < 25) {
            LOGV("[mview] 帧率偏低: %lu fps / 单帧 %.1f ms\n",
                 (unsigned long)fps,
                 (double)s_prof_us_sum / (double)s_prof_n / 1000.0);
        }
        s_prof_n = 0;
        s_prof_us_sum = 0;
    }
}

#define MV_TEXT_BAND_ROWS   12

static uint16_t s_text_drawn_y = 0;
static uint16_t s_text_drawn_w = 0;
static uint16_t s_text_drawn_h = 0;

static int16_t s_text_slide_x = -1;

static void erase_rect(int16_t x0, int16_t y0, int16_t x1, int16_t y1)
{
    if (x0 < MV_TEXT_X) x0 = MV_TEXT_X;
    if (x1 > MV_W) x1 = MV_W;
    if (y0 < 0) y0 = 0;
    if (y1 > MV_H) y1 = MV_H;
    if (x1 <= x0 || y1 <= y0) return;
    tft.fillRect(x0, y0, (uint16_t)(x1 - x0), (uint16_t)(y1 - y0), MV_BG);
}

static void erase_prev(int16_t nx, int16_t ny, int16_t nw, int16_t nh)
{
    if (s_text_drawn_h == 0 || s_text_slide_x < 0) return;

    const int16_t ox0 = s_text_slide_x;
    const int16_t oy0 = (int16_t)s_text_drawn_y;
    const int16_t ox1 = (int16_t)(ox0 + (int16_t)s_text_drawn_w);
    const int16_t oy1 = (int16_t)(oy0 + (int16_t)s_text_drawn_h);
    const int16_t ny1 = (int16_t)(ny + nh);
    const int16_t nx1 = (int16_t)(nx + nw);

    if (ny > oy0)  erase_rect(ox0, oy0, ox1, ny);
    if (oy1 > ny1) erase_rect(ox0, ny1, ox1, oy1);

    const int16_t y0 = (oy0 > ny) ? oy0 : ny;
    const int16_t y1 = (oy1 < ny1) ? oy1 : ny1;
    if (y1 <= y0) return;
    if (nx > ox0)  erase_rect(ox0, y0, nx, y1);
    if (ox1 > nx1) erase_rect(nx1, y0, ox1, y1);
}

static void draw_text_at(int16_t xoff)
{

    const uint32_t crc_seen = media_relay_text_crc();
    size_t len = 0;
    uint16_t x = 0, y = 0, w = 0, h = 0;
    uint8_t bpp = 0;
    const uint16_t *pal = NULL;

    const uint8_t *d = media_relay_text(&len, &x, &y, &w, &h, &bpp, &pal);
    if (d == NULL || pal == NULL || w == 0 || h == 0) {

        if (s_text_drawn_h > 0 && s_text_slide_x >= 0) {
            erase_rect(s_text_slide_x, (int16_t)s_text_drawn_y,
                       (int16_t)(s_text_slide_x + (int16_t)s_text_drawn_w),
                       (int16_t)((int16_t)s_text_drawn_y + (int16_t)s_text_drawn_h));
            s_text_drawn_w = 0;
            s_text_drawn_h = 0;
        }
        s_text_slide_x = -1;
        return;
    }

    if (bpp != 4) {
        LOGE("[mview] 文字位图 bpp=%u 不支持（只认 4，请更新 App）\n", (unsigned)bpp);
        s_text_done_crc = crc_seen;
        return;
    }
    if (w > MV_TEXT_MAX_W || x + w > MV_W || y >= MV_H) {
        LOGV("[mview] 文字位图 %ux%u @%u,%u 超出右区布局\n",
             (unsigned)w, (unsigned)h, (unsigned)x, (unsigned)y);
        s_text_done_crc = crc_seen;
        return;
    }

    const uint16_t text_bot = (uint16_t)(MV_TEXT_Y + MV_TEXT_MAX_H);
    if ((int)y + (int)h > (int)text_bot) {
        h = (y <= text_bot) ? (uint16_t)(text_bot - y) : 0;
    }

    const size_t stride = (size_t)(w + 1) / 2;

    static uint16_t band[MV_TEXT_MAX_W * MV_TEXT_BAND_ROWS];

    const int16_t sx = (int16_t)((int16_t)x + xoff);

    /* 即使新图完全出屏，也要先擦上一帧的差集。 */

    if (sx >= MV_W) {
        erase_prev(sx, (int16_t)y, (int16_t)w, 0);
        s_text_drawn_w = 0;
        s_text_drawn_h = 0;
        s_text_slide_x = sx;

        s_text_done_crc = crc_seen;
        return;
    }

    erase_prev(sx, (int16_t)y, (int16_t)w, (int16_t)h);
    s_text_slide_x = sx;

    uint16_t r = 0;
    while (r < h) {
        uint16_t n = (uint16_t)((h - r) > MV_TEXT_BAND_ROWS ? MV_TEXT_BAND_ROWS : (h - r));
        uint16_t *dst = band;
        for (uint16_t k = 0; k < n; k++) {
            const uint8_t *src = d + (size_t)(r + k) * stride;
            for (uint16_t c = 0; c < w; c++) {
                const uint8_t b = src[c >> 1];

                const uint8_t idx = (c & 1) ? (uint8_t)(b & 0x0F) : (uint8_t)(b >> 4);
                *dst++ = pal[idx];
            }
        }
        tft.pushImage(sx, (uint16_t)(y + r), w, n, band);
        r = (uint16_t)(r + n);
    }

    s_text_drawn_y = y;
    s_text_drawn_w = w;
    s_text_drawn_h = h;
    s_text_done_crc = crc_seen;
}

static void draw_text(void) { draw_text_at(0); }

#define BAR_TICK_CLAMP_MS    300

#define BAR_SEEK_JUMP_MS     2500

#define BAR_CORR_PER_FRAME   0.30f

static bool     s_bar_valid   = false;
static int64_t  s_bar_ms      = 0;
static int64_t  s_bar_dur_ms  = 0;
static int      s_bar_st      = 0;
static float    s_bar_err_ms  = 0.0f;
static uint32_t s_bar_rx_seen = 0;
static uint32_t s_bar_tick_ms = 0;
static int      s_bar_px      = -1;

static int s_bar_y_last = MV_H;

static void bar_sync(uint32_t now)
{
    int st = 0, pos_s = 0, dur_s = 0, vol = -1;
    if (!media_relay_playback(&st, &pos_s, &dur_s, &vol)) return;
    int pos_ms = 0, dur_ms = 0;
    uint32_t rx = 0;
    if (!media_relay_progress(&pos_ms, &dur_ms, &rx)) return;
    if (dur_ms <= 0) dur_ms = dur_s * 1000;

    if (!s_bar_valid) {

        s_bar_ms      = pos_ms;
        s_bar_dur_ms  = dur_ms;
        s_bar_st      = st;
        s_bar_tick_ms = now;
        s_bar_rx_seen = rx;
        s_bar_err_ms  = 0.0f;
        s_bar_valid   = true;
        return;
    }

    int32_t dt = (int32_t)(now - s_bar_tick_ms);
    if (dt < 0) dt = 0;
    if (dt > BAR_TICK_CLAMP_MS) dt = BAR_TICK_CLAMP_MS;
    if (s_bar_st == 1) s_bar_ms += dt;
    s_bar_tick_ms = now;

    if (s_bar_err_ms > 1.0f || s_bar_err_ms < -1.0f) {
        const float take = s_bar_err_ms * BAR_CORR_PER_FRAME;
        s_bar_ms += (int64_t)take;
        s_bar_err_ms -= take;
    } else if (s_bar_err_ms != 0.0f) {
        s_bar_ms += (int64_t)s_bar_err_ms;
        s_bar_err_ms = 0.0f;
    }

    if (rx != s_bar_rx_seen) {
        s_bar_rx_seen = rx;

        const int64_t target = (int64_t)pos_ms + (int64_t)(now - rx);
        const int64_t err = target - s_bar_ms;
        const bool song_changed =
            (dur_ms > 0 && s_bar_dur_ms > 0 &&
             (dur_ms > s_bar_dur_ms + 1000 || dur_ms < s_bar_dur_ms - 1000));
        if (song_changed || err > BAR_SEEK_JUMP_MS || err < -BAR_SEEK_JUMP_MS) {
            s_bar_ms = target;
            s_bar_err_ms = 0.0f;
        } else {
            s_bar_err_ms = (float)err;
        }
        if (dur_ms > 0) s_bar_dur_ms = dur_ms;
    }
    s_bar_st = st;

    if (s_bar_ms < 0) {
        s_bar_ms = 0;
        s_bar_err_ms = 0.0f;
    }
    if (s_bar_dur_ms > 0 && s_bar_ms > s_bar_dur_ms) {
        s_bar_ms = s_bar_dur_ms;
        s_bar_err_ms = 0.0f;
    }
}

static int bar_inset(int dy)
{
    const int cd   = 2;
    const int half = MV_BAR_H / 2;
    if (MV_BAR_H < 2 * cd) return 0;
    const int d = (dy < half) ? dy : (MV_BAR_H - 1 - dy);
    return (d >= cd) ? 0 : (cd - d);
}

static void bar_draw_track(int y)
{
    for (int dy = 0; dy < MV_BAR_H; dy++) {
        const int in = bar_inset(dy);
        tft.fillRect((int16_t)(MV_BAR_X + in), (int16_t)(y + dy),
                     (uint16_t)(MV_BAR_W - 2 * in), 1, MV_BAR_TRACK);
    }
}

static void bar_draw_fill(int y, int w)
{
    if (w <= 0) return;
    for (int dy = 0; dy < MV_BAR_H; dy++) {
        const int in = bar_inset(dy);
        const int row = w - 2 * in;
        if (row <= 0) continue;
        tft.fillRect((int16_t)(MV_BAR_X + in), (int16_t)(y + dy),
                     (uint16_t)row, 1, MV_BAR_FILL);
    }
}

static void draw_bar_at_ms(int y, int64_t pos_ms, int64_t dur_ms)
{
    bar_draw_track(y);

    if (dur_ms <= 0) return;
    if (pos_ms < 0) pos_ms = 0;
    if (pos_ms > dur_ms) pos_ms = dur_ms;

    int fillw = (int)((int64_t)MV_BAR_W * pos_ms / dur_ms);
    if (fillw <= 0) return;
    if (fillw < MV_BAR_H) fillw = MV_BAR_H;

    bar_draw_fill(y, fillw);
}

static int bar_fill_px(void)
{
    if (!s_bar_valid || s_bar_dur_ms <= 0) return 0;
    int64_t v = s_bar_ms;
    if (v < 0) v = 0;
    if (v > s_bar_dur_ms) v = s_bar_dur_ms;
    int w = (int)((int64_t)MV_BAR_W * v / s_bar_dur_ms);
    if (w > 0 && w < MV_BAR_H) w = MV_BAR_H;
    return w;
}

/* 进度条增量绘制，避免整条刷新闪烁。 */

static void bar_paint_delta(int y, int oldw, int neww)
{

    if (neww <= 0) { bar_draw_track(y); return; }

    if (oldw <= 0 || oldw >= MV_BAR_W || neww < oldw - 8) {
        draw_bar_at_ms(y, s_bar_ms, s_bar_dur_ms);
        return;
    }
    if (neww == oldw) return;

    for (int dy = 0; dy < MV_BAR_H; dy++) {
        const int in = bar_inset(dy);
        if (neww > oldw) {
            tft.fillRect((int16_t)(MV_BAR_X + oldw - in), (int16_t)(y + dy),
                         (uint16_t)(neww - oldw), 1, MV_BAR_FILL);
        } else {

            tft.fillRect((int16_t)(MV_BAR_X + neww - in), (int16_t)(y + dy),
                         (uint16_t)(oldw - neww), 1, MV_BAR_TRACK);
        }
    }
}

#define MV_BOTTOM_PROBE     0

static bool     s_ent_on = false;
static uint32_t s_ent_t0 = 0;

static int16_t  s_ent_text_x = -1;

static float ease_out3(uint32_t p, uint32_t dur)
{
    if (p >= dur || dur == 0) return 1.0f;
    const float k = 1.0f - (float)p / (float)dur;
    return 1.0f - k * k * k;
}

static float ease_in3(uint32_t p, uint32_t dur)
{
    if (p >= dur || dur == 0) return 1.0f;
    const float k = (float)p / (float)dur;
    return k * k * k;
}

static void ent_tick(uint32_t now)
{
    /* 用有符号时间差，避免本帧时间早于起点时下溢。 */

    const int32_t age = (int32_t)(now - s_ent_t0);
    const uint32_t t = (age < 0) ? 0U : (uint32_t)age;

    if ((int32_t)(now - s_next_ms) < 0) return;
    uint32_t dt = now - s_last_ms;
    if (dt > 300) dt = 300;
    s_last_ms = now;
    s_next_ms += MV_FRAME_MS;
    if ((int32_t)(now - s_next_ms) > (int32_t)MV_FRAME_MS) s_next_ms = now + MV_FRAME_MS;

    const uint16_t arm_a = (t >= MV_ENT_ARM_MS)
                         ? (uint16_t)255
                         : (uint16_t)(255UL * t / MV_ENT_ARM_MS);

    if (t >= MV_ENT_TEXT_T0) {
        const bool tlast = (t + MV_FRAME_MS >= MV_ENT_TEXT_T1);
        int16_t xoff;
        if (t >= MV_ENT_TEXT_T1 || tlast) {
            xoff = 0;
        } else {
            const float e = ease_out3(t - MV_ENT_TEXT_T0, MV_ENT_TEXT_MS);
            xoff = (int16_t)((float)MV_ENT_TEXT_FROM * (1.0f - e));
        }
        if (xoff != s_ent_text_x) {
            draw_text_at(xoff);
            s_ent_text_x = xoff;
        }
    }

    int cx_off;
    if (t < MV_ENT_SLIDE_T0) {
        cx_off = MV_ENT_SLIDE_FROM;
    } else if (t < MV_ENT_SLIDE_T1) {
        const float e = ease_out3(t - MV_ENT_SLIDE_T0, MV_ENT_SLIDE_MS);
        cx_off = (int)((float)MV_ENT_SLIDE_FROM * (1.0f - e));
    } else {
        cx_off = 0;
    }

    float deg = 0.0f;
    if (t >= MV_ENT_SLIDE_T1) {
        s_angle += (float)MV_ROT_DPS * (float)dt / 1000.0f;
        if (s_angle >= 360.0f) s_angle -= 360.0f;
        deg = s_angle;
    }

    memset(s_dst, 0, (size_t)MV_CANVAS_S * MV_CANVAS_S * 2);
    render_disc(deg, (float)cx_off);
    composite_arm(arm_a);
    push_canvas();

    if (t >= MV_ENT_BAR_T0 && s_bar_valid) {
        const float e = ease_out3(t - MV_ENT_BAR_T0, MV_ENT_BAR_MS);
        const int by = MV_H + (int)((float)(MV_BAR_Y - MV_H) * e);

        if (by < s_bar_y_last) {
            tft.fillRect(MV_BAR_X, (int16_t)(by + MV_BAR_H), MV_BAR_W,
                         (uint16_t)(s_bar_y_last - by), MV_BG);
            s_bar_y_last = by;
        }
        draw_bar_at_ms(by, s_bar_ms, s_bar_dur_ms);
        s_bar_px = bar_fill_px();
    }

    if (t >= MV_ENT_END_MS) {
        s_ent_on = false;
        s_last_ms = now;
        s_next_ms = now + MV_FRAME_MS;

        /* 入场结束后整条重画，校准到 MV_BAR_Y。 */

        if (s_bar_valid) {
            draw_bar_at_ms(MV_BAR_Y, s_bar_ms, s_bar_dur_ms);
            s_bar_y_last = MV_BAR_Y;
            s_bar_px     = bar_fill_px();
        }
        LOGV("[mview] 入场动画完成 %lu ms（唱臂 %u / 滑入 %u / 进度条 %u）\n",
             (unsigned long)t,
             (unsigned)MV_ENT_ARM_MS,
             (unsigned)MV_ENT_SLIDE_MS, (unsigned)MV_ENT_BAR_MS);

        if (MV_BOTTOM_PROBE) {
            static const int16_t kProbeY[4] = { 171, 167, 163, 159 };
            static const int16_t kProbeW[4] = { 320, 240, 160,  80 };
            for (int i = 0; i < 4; i++) {
                tft.drawFastHLine(0, kProbeY[i], kProbeW[i], MV_BAR_FILL);
            }
        }
    }
}

static bool     s_swap_on = false;
static uint32_t s_swap_t0 = 0;

static bool swap_tick(uint32_t now)
{
    if (!s_swap_on) return false;

    const int32_t age = (int32_t)(now - s_swap_t0);
    if (age < 0) return true;
    const uint32_t t = (uint32_t)age;

    if (t >= MV_SWAP_TOTAL_MS) {

        s_swap_on = false;
        s_last_ms = now;
        s_next_ms = now + MV_FRAME_MS;
        return false;
    }

    if (t >= MV_SWAP_SLIDE_MS) return true;

    if ((int32_t)(now - s_next_ms) < 0) return true;

    s_last_ms = now;
    s_next_ms += MV_FRAME_MS;
    if ((int32_t)(now - s_next_ms) > (int32_t)MV_FRAME_MS) s_next_ms = now + MV_FRAME_MS;

    const float e = ease_out3(t, MV_SWAP_SLIDE_MS);

    const float off = (t + MV_FRAME_MS >= MV_SWAP_SLIDE_MS)
                    ? 0.0f
                    : (float)MV_SWAP_SLIDE_FROM * (1.0f - e);

    memset(s_dst, 0, (size_t)MV_CANVAS_S * MV_CANVAS_S * 2);
    render_disc(0.0f, off);
    composite_arm(255);
    push_canvas();
    return true;
}

static bool     s_exit_on    = false;
static bool     s_exit_done  = false;
static uint32_t s_exit_t0    = 0;
static float    s_exit_off0  = 0.0f;
static uint16_t s_exit_arm0  = 255;

static int16_t  s_exit_text_x = 0;

static int16_t  s_exit_text_off0 = 0;
static bool     s_exit_blacked      = false;

static void exit_tick(uint32_t now)
{
    /* 用有符号时间差，避免退场直接跳到结尾。 */

    const int32_t age = (int32_t)(now - s_exit_t0);
    const uint32_t t = (age < 0) ? 0U : (uint32_t)age;

    if (t >= MV_EXIT_END_MS) {
        if (!s_exit_blacked) {
            s_exit_blacked = true;
            tft.fillScreen(MV_BG);
            s_text_drawn_w = 0;
            s_text_drawn_h = 0;
            s_text_slide_x = -1;

            s_bar_valid = false;
            s_bar_px = -1;
            LOGV("[mview] 退场：动作演完（%u ms），清屏黑屏 %u ms\n",
                 (unsigned)MV_EXIT_END_MS, (unsigned)MV_EXIT_BLACK_MS);
        }
        if (t >= MV_EXIT_DONE_MS) {
            s_exit_on   = false;
            s_exit_done = true;
            s_last_ms = now;
            s_next_ms = now + MV_FRAME_MS;
            LOGVLN("[mview] 退场动画结束，电池界面可以接手了");
        }
        return;
    }

    if (t < MV_EXIT_SLIDE_T0) {

        if ((int32_t)(now - s_next_ms) < 0) return;
        s_last_ms = now;
        s_next_ms += MV_FRAME_MS;
        if ((int32_t)(now - s_next_ms) > (int32_t)MV_FRAME_MS) s_next_ms = now + MV_FRAME_MS;

        if (!s_bar_valid) {

            if (s_bar_y_last < MV_H) {
                tft.fillRect(MV_BAR_X, MV_BAR_Y, MV_BAR_W, MV_BAR_H, MV_BG);
                s_bar_y_last = MV_H;
            }
            return;
        }
        const float e = ease_in3(t, MV_EXIT_BAR_MS);
        const int by = MV_BAR_Y + (int)((float)(MV_H - MV_BAR_Y) * e);

        if (by > s_bar_y_last) {
            tft.fillRect(MV_BAR_X, s_bar_y_last, MV_BAR_W,
                         (uint16_t)(by - s_bar_y_last), MV_BG);
            s_bar_y_last = by;
        }

        draw_bar_at_ms(by, s_bar_ms, s_bar_dur_ms);
        return;
    }

    if (t < MV_EXIT_ARM_T0) {
        if ((int32_t)(now - s_next_ms) < 0) return;
        s_last_ms = now;
        s_next_ms += MV_FRAME_MS;
        if ((int32_t)(now - s_next_ms) > (int32_t)MV_FRAME_MS) s_next_ms = now + MV_FRAME_MS;

        const uint32_t tp = t - MV_EXIT_SLIDE_T0;

        if (s_text_drawn_h > 0) {
            const bool tlast = (t + MV_FRAME_MS >= MV_EXIT_ARM_T0);
            int16_t tx;
            if (tlast || tp >= MV_EXIT_SLIDE_MS) {
                tx = (int16_t)MV_ENT_TEXT_FROM;
            } else {
                const float et = ease_in3(tp, MV_EXIT_SLIDE_MS);
                tx = (int16_t)((float)s_exit_text_off0 +
                               ((float)MV_ENT_TEXT_FROM - (float)s_exit_text_off0) * et);
            }
            if (tx != s_exit_text_x) {
                draw_text_at(tx);
                s_exit_text_x = tx;
            }
        }

        const float e = ease_in3(tp, MV_EXIT_SLIDE_MS);
        const float off = s_exit_off0 + ((float)MV_ENT_SLIDE_FROM - s_exit_off0) * e;

        memset(s_dst, 0, (size_t)MV_CANVAS_S * MV_CANVAS_S * 2);
        render_disc(s_angle, off);
        composite_arm(255);
        push_canvas();
        return;
    }

    if (s_text_slide_x >= 0) {

        if (s_text_drawn_h > 0 && s_text_slide_x < MV_W) {
            erase_rect(s_text_slide_x, (int16_t)s_text_drawn_y,
                       (int16_t)(s_text_slide_x + (int16_t)s_text_drawn_w),
                       (int16_t)((int16_t)s_text_drawn_y + (int16_t)s_text_drawn_h));
        }
        s_text_drawn_w = 0;
        s_text_drawn_h = 0;
        s_text_slide_x = -1;
    }

    if ((int32_t)(now - s_next_ms) < 0) return;
    s_last_ms = now;
    s_next_ms += MV_FRAME_MS;
    if ((int32_t)(now - s_next_ms) > (int32_t)MV_FRAME_MS) s_next_ms = now + MV_FRAME_MS;

    const float e = ease_in3(t - MV_EXIT_ARM_T0, MV_EXIT_ARM_MS);
    const uint16_t a = (uint16_t)((float)s_exit_arm0 * (1.0f - e));

    memset(s_dst, 0, (size_t)MV_CANVAS_S * MV_CANVAS_S * 2);
    composite_arm(a);
    push_canvas();
}

bool media_view_available(void)
{

    if (media_relay_playback(NULL, NULL, NULL, NULL)) return true;
    if (media_relay_cover_crc() != 0) return true;
    return media_relay_has_text();
}

bool media_view_enter(void)
{
    if (!media_view_available()) {
        LOGELN("[mview] 没有状态帧，媒体页不可用");
        return false;
    }
    if (!ensure_buffers()) return false;
    if (!media_relay_has_text()) {

        LOGVLN("[mview] 进入媒体页：还没有文字位图");
    }

    tft.setRotation(MV_ROTATION);
    tft.fillScreen(MV_BG);

    s_text_drawn_w = 0;
    s_text_drawn_h = 0;
    s_text_slide_x = -1;

    s_angle = 0.0f;

    s_last_ms = millis();
    s_next_ms = s_last_ms + MV_FRAME_MS;
    s_prof_n = 0;
    s_prof_us_sum = 0;
    s_cover_done_crc = 0;
    s_text_done_crc = 0;
    s_has_cover = false;
    s_entered = true;

    memset(s_dst, 0, (size_t)MV_CANVAS_S * MV_CANVAS_S * 2);

    if (decode_cover()) {
        s_cover_done_crc = media_relay_cover_crc();
        s_has_cover = true;
    }

    s_bar_valid   = false;
    s_bar_ms      = 0;
    s_bar_dur_ms  = 0;
    s_bar_st      = 0;
    s_bar_err_ms  = 0.0f;
    s_bar_rx_seen = 0;
    s_bar_px      = -1;
    s_bar_y_last = MV_H;
    s_ent_text_x = -1;

    s_swap_on = false;

    s_exit_on = false;
    s_exit_done = false;
    s_exit_text_x = 0;
    s_exit_text_off0 = 0;
    s_exit_blacked = false;
    s_disc_off = 0.0f;
    s_arm_fade = 255;
    s_ent_t0 = millis();
    s_ent_on = true;

    LOGV("[mview] 媒体页入场（封面 %s / 文字 %s / 唱片 %dpx + 唱臂 %dx%d @(%d,%d)）\n",
         s_has_cover ? "有" : "无",
         media_relay_has_text() ? "有" : "无",
         (int)(MV_DISC_R * 2),
         (int)PLAYER_ARM_W, (int)PLAYER_ARM_H,
         (int)PLAYER_ARM_X, (int)PLAYER_ARM_Y);
    return true;
}

bool media_view_exit_begin(void)
{

    if (s_exit_done) return false;
    if (!s_entered)  return false;
    if (s_exit_on)   return true;

    s_ent_on        = false;
    s_swap_on       = false;

    s_exit_on   = true;
    s_exit_t0   = millis();
    s_exit_off0 = s_disc_off;
    s_exit_arm0 = s_arm_fade;
    s_exit_text_off0 = (s_ent_text_x > 0) ? s_ent_text_x : 0;
    s_exit_text_x    = s_exit_text_off0;
    s_ent_text_x     = -1;
    s_exit_blacked   = false;
    s_bar_y_last = MV_BAR_Y;

    s_last_ms = s_exit_t0;
    s_next_ms = s_exit_t0 + MV_FRAME_MS;

    LOGV("[mview] 退场：进度条下滑 %u + 唱片滑出 %u + 唱臂淡出 %u + 黑屏 %u ms\n",
         (unsigned)MV_EXIT_BAR_MS, (unsigned)MV_EXIT_SLIDE_MS,
         (unsigned)MV_EXIT_ARM_MS, (unsigned)MV_EXIT_BLACK_MS);
    return true;
}

bool media_view_exit_finished(void)
{
    return s_exit_done;
}

void media_view_exit(void)
{
    s_entered = false;

    s_ent_on = false;
    s_ent_text_x = -1;
    s_swap_on = false;
    s_exit_on = false;
    s_exit_done = false;
    s_exit_text_x = 0;
    s_exit_text_off0 = 0;
    s_exit_blacked = false;

    s_text_slide_x = -1;

}

void media_view_restore_rotation(void)
{
    tft.setRotation(MV_ROTATION_BASE);
}

void media_view_tick(bool paused)
{
    if (!s_entered) return;

    const uint32_t now = millis();

    if (s_exit_on) {
        exit_tick(now);
        return;
    }

    if (s_exit_done) return;

    bar_sync(now);

    if (s_ent_on) {
        ent_tick(now);
        return;
    }

    const uint32_t cc = media_relay_cover_crc();
    if (cc != 0 && cc != s_cover_done_crc) {

        if (cc != s_cover_fail_crc) {
            s_cover_fail_crc = cc;
            s_cover_fail_n   = 0;
        }

        const bool ready = (s_cover_fail_n == 0) ||
                           (millis() - s_cover_fail_ms >= 2000UL);

        if (ready && s_cover_fail_n < 3) {
            if (decode_cover()) {
                s_cover_done_crc = cc;
                s_cover_fail_n   = 0;
                s_has_cover = true;
                s_angle = 0.0f;

                s_swap_t0 = millis();
                s_swap_on = true;
                s_last_ms = s_swap_t0;
                s_next_ms = s_swap_t0 + MV_FRAME_MS;
                LOGV("[mview] 换唱片：新封面从左滑入 %u ms + 到位静止 %u ms\n",
                     (unsigned)MV_SWAP_SLIDE_MS, (unsigned)MV_SWAP_HOLD_MS);
            } else {
                s_cover_fail_ms = millis();
                s_cover_fail_n++;

                if (s_cover_fail_n >= 3) s_cover_done_crc = cc;
            }
        }
    }

    const uint32_t tc = media_relay_text_crc();
    if (tc != 0 && tc != s_text_done_crc) {
        draw_text();
    }

    if (s_bar_valid) {
        const int px = bar_fill_px();
        if (px != s_bar_px) {
            bar_paint_delta(MV_BAR_Y, s_bar_px, px);
            s_bar_px = px;
        }
    }

    if (swap_tick(now)) return;

    /* 旋转角按时间积分，与帧率无关。 */

    int st = 0, pos = 0, dur = 0, vol = -1;
    const bool has_pb = media_relay_playback(&st, &pos, &dur, &vol);
    const bool spinning = has_pb ? (st == 1) : true;

    static int s_st_seen = -1;
    if (has_pb && st != s_st_seen) {
        s_st_seen = st;
        if (st != 1) {
            LOGV("[mview] 播放状态 st=%d（非播放态，唱片停转）\n", st);
        }
    }

    if (paused || !s_has_cover || !spinning) {
        /* 冻结时对齐节拍，避免恢复时连续补帧。 */
        s_last_ms = now;
        s_next_ms = now + MV_FRAME_MS;
        return;
    }

    if ((int32_t)(now - s_next_ms) < 0) return;

    uint32_t dt = now - s_last_ms;
    if (dt > 300) dt = 300;
    s_last_ms = now;

    s_next_ms += MV_FRAME_MS;

    if ((int32_t)(now - s_next_ms) > (int32_t)MV_FRAME_MS) s_next_ms = now + MV_FRAME_MS;

    s_angle += (float)MV_ROT_DPS * (float)dt / 1000.0f;
    if (s_angle >= 360.0f) s_angle -= 360.0f;

    render_frame();
}

void media_view_invalidate_cover(void)
{
    s_cover_done_crc = 0;
}

void media_view_invalidate_text(void)
{
    s_text_done_crc = 0;
}

float media_view_angle(void)
{
    return s_angle;
}
