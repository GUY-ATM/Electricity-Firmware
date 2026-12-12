#include "media_player.h"
#include "fw_log.h"
#include "media_store.h"

#include <TFT_eSPI.h>
#include <string.h>

extern TFT_eSPI tft;

#define MP_W            172
#define MP_H            320
#define MP_STRIP_ROWS   16
#define MP_STRIP_COUNT  (MP_H / MP_STRIP_ROWS)

#define MP_STRIP_RGB_BYTES  (MP_W * MP_STRIP_ROWS * 2)

#define MP_RLE_MAX          6144

static media_clip_t s_clip;
static bool  s_loaded  = false;
static bool  s_running = false;
/* 加载成功不代表已出图，以成功绘制为准。 */

static bool  s_drawn   = false;
static uint16_t s_next_idx = 0;

static uint32_t s_interval_ms = 100;
static uint32_t s_next_ms     = 0;
static uint32_t s_last_cost   = 0;

static uint16_t s_pal[256];

static uint16_t s_raw[MP_STRIP_RGB_BYTES / 2];

static uint16_t s_out[MP_W * MP_STRIP_ROWS];

static uint8_t s_rle[MP_RLE_MAX];

static inline uint16_t rd_u16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t strip_raw_bytes(uint8_t format)
{
    switch (format) {
        case MEDIA_FMT_I4:     return (uint32_t)MP_W * MP_STRIP_ROWS / 2;
        case MEDIA_FMT_I8:     return (uint32_t)MP_W * MP_STRIP_ROWS;
        default:               return (uint32_t)MP_W * MP_STRIP_ROWS * 2;
    }
}

static uint32_t palette_bytes(uint8_t format)
{
    switch (format) {
        case MEDIA_FMT_I4: return 16 * 2;
        case MEDIA_FMT_I8: return 256 * 2;
        default:           return 0;
    }
}

static uint32_t rle_decode(const uint8_t *src, uint32_t len, uint8_t *dst, uint32_t dst_max)
{
    uint32_t p = 0, d = 0;
    while (p < len && d < dst_max) {
        uint8_t c = src[p++];
        if (c & 0x80) {
            if (p >= len) break;
            uint8_t v = src[p++];
            uint32_t n = (uint32_t)(c & 0x7F) + 3u;
            if (d + n > dst_max) n = dst_max - d;
            memset(dst + d, v, n);
            d += n;
        } else {
            uint32_t n = (uint32_t)(c & 0x7F) + 1u;
            if (p + n > len)    n = len - p;
            if (d + n > dst_max) n = dst_max - d;
            if (n == 0) break;
            memcpy(dst + d, src + p, n);
            p += n;
            d += n;
        }
    }
    return d;
}

static bool draw_frame(uint16_t idx)
{
    if (!s_clip.valid) return false;
    if (idx >= s_clip.frames) idx = 0;

    uint8_t tmp[4];
    uint32_t frame_pos;
    if (s_clip.frames <= 1) {
        if (!media_store_read(MEDIA_WPAK_HEADER, tmp, 4)) return false;
        frame_pos = (rd_u32(tmp) == 4u) ? (MEDIA_WPAK_HEADER + 4u) : MEDIA_WPAK_HEADER;
    } else {
        if (!media_store_read(MEDIA_WPAK_HEADER + (uint32_t)idx * 4u, tmp, 4)) return false;
        frame_pos = MEDIA_WPAK_HEADER + rd_u32(tmp);
    }

    uint32_t pal_bytes = palette_bytes(s_clip.format);
    if (pal_bytes > 0) {
        uint8_t pb[512];
        if (!media_store_read(frame_pos, pb, pal_bytes)) return false;
        uint32_t n = pal_bytes / 2;
        for (uint32_t i = 0; i < n; i++) s_pal[i] = rd_u16(pb + i * 2);
    }

    uint32_t pos = frame_pos + pal_bytes;
    uint32_t raw_bytes = strip_raw_bytes(s_clip.format);
    uint8_t *raw = (uint8_t *)s_raw;

    uint32_t t0 = millis();

    for (uint32_t s = 0; s < MP_STRIP_COUNT; s++) {

        if (!media_store_read(pos, tmp, 2)) return false;
        uint32_t len = rd_u16(tmp);
        pos += 2;
        if (len == 0 || len > MP_RLE_MAX) {

            return false;
        }
        if (!media_store_read(pos, s_rle, len)) return false;
        pos += len;

        uint32_t got = rle_decode(s_rle, len, raw, raw_bytes);
        if (got < raw_bytes) {

            memset(raw + got, 0, raw_bytes - got);
        }

        int y = (int)s * MP_STRIP_ROWS;
        if (s_clip.format == MEDIA_FMT_RGB565) {
            /* 数据已是小端 RGB565，可直接推屏。 */

            tft.pushImage(0, y, MP_W, MP_STRIP_ROWS, s_raw);
        } else if (s_clip.format == MEDIA_FMT_I4) {
            const uint32_t px = (uint32_t)MP_W * MP_STRIP_ROWS;
            for (uint32_t i = 0; i < px; i++) {
                uint8_t b = raw[i >> 1];
                uint8_t v = (i & 1u) ? (uint8_t)(b & 0x0F) : (uint8_t)(b >> 4);
                s_out[i] = s_pal[v];
            }
            tft.pushImage(0, y, MP_W, MP_STRIP_ROWS, s_out);
        } else {
            const uint32_t px = (uint32_t)MP_W * MP_STRIP_ROWS;
            for (uint32_t i = 0; i < px; i++) {
                s_out[i] = s_pal[raw[i]];
            }
            tft.pushImage(0, y, MP_W, MP_STRIP_ROWS, s_out);
        }
    }

    s_last_cost = millis() - t0;
    return true;
}

bool media_player_load(void)
{
    s_loaded  = false;
    s_running = false;
    s_drawn   = false;

    const media_clip_t *c = media_store_clip();
    if (c == NULL || !c->valid) return false;
    if (c->kind != MEDIA_KIND_STATIC && c->kind != MEDIA_KIND_ANIM) return false;

    s_clip = *c;
    s_interval_ms = (c->fps > 0) ? (1000u / c->fps) : 100u;
    if (s_interval_ms < 16u) s_interval_ms = 16u;

    s_loaded = true;
    LOGV("[play] 载入 %s: %u 帧 %u fps (%lu ms/帧), 格式 %u\n",
         s_clip.kind == MEDIA_KIND_ANIM ? "动态" : "静态",
         (unsigned)s_clip.frames, (unsigned)s_clip.fps,
         (unsigned long)s_interval_ms, (unsigned)s_clip.format);
    return true;
}

bool media_player_active(void) { return s_loaded && s_drawn; }

bool media_player_start(void)
{
    if (!s_loaded) return false;

    s_next_idx = 0;

    if (!draw_frame(0)) {
        LOGELN("[play] 第 0 帧解码失败，放弃播放");
        s_running = false;
        s_drawn   = false;
        return false;
    }
    s_drawn    = true;
    s_next_idx = (uint16_t)((s_clip.kind == MEDIA_KIND_ANIM && s_clip.frames > 1) ? 1 : 0);
    s_running  = true;
    s_next_ms  = millis() + s_interval_ms;

    LOGV("[play] 开始播放，单帧耗时 %lu ms\n", (unsigned long)s_last_cost);

    if (s_clip.kind == MEDIA_KIND_STATIC) {

        s_running = false;
        LOGVLN("[play] 静态壁纸已上屏，停止刷屏");
    }
    return true;
}

void media_player_stop(void)
{

    s_running = false;
    s_drawn   = false;
}

void media_player_tick(bool paused)
{
    if (!s_loaded || !s_running) return;
    if (s_clip.kind != MEDIA_KIND_ANIM) return;
    if (s_clip.frames <= 1) return;

    uint32_t now = millis();

    if (paused) {

        s_next_ms = now + s_interval_ms;
        return;
    }

    if ((int32_t)(now - s_next_ms) < 0) return;

    if (draw_frame(s_next_idx)) {
        s_next_idx = (uint16_t)((s_next_idx + 1u) % s_clip.frames);
    } else {

        s_running = false;
        LOGELN("[play] 解码失败，播放中止");
        return;
    }

    s_next_ms += s_interval_ms;
    /* 落后超过一帧就重置节拍，不追帧。 */
    if ((int32_t)(now - s_next_ms) > 0) {
        s_next_ms = now + s_interval_ms;
    }
}

uint32_t media_player_last_frame_ms(void) { return s_last_cost; }
