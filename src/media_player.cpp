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

#include "wp_jpeg.h"
#include <esp32-hal-cpu.h>
#include <esp_heap_caps.h>

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>

// Only the loop pushes TFT. The worker prepares one back buffer at a time.
static uint32_t s_raw_offset;
// RAW565 only: reuse the two legacy strip buffers. Never let the worker touch TFT.
static_assert(MP_H % MP_STRIP_ROWS == 0, "incomplete strip");
static const uint8_t *s_mapped = nullptr;
static const uint8_t *s_strip_src;
static uint16_t *s_strip_dst;
static uint32_t s_copy_us, s_wait_us, s_wait_sum, s_peak_ms;
static void copy_strip() {
    const uint32_t t = micros();
    memcpy(s_strip_dst, s_strip_src, MP_STRIP_RGB_BYTES);
    s_copy_us += micros()-t;
}
static bool video_format() {
    return s_clip.format == MEDIA_FMT_JPEG || s_clip.format == MEDIA_FMT_RAW565;
}
static uint8_t *s_jpg = nullptr;
static uint16_t *s_pixels = nullptr, *s_front = nullptr;
static TaskHandle_t s_worker = nullptr;
static SemaphoreHandle_t s_done = nullptr;
static bool s_pending, s_ok;
static bool parallel_video() { return s_worker && (s_mapped || s_front); }
static uint32_t s_bytes, s_decode_ms, s_read_ms, s_target;
static uint32_t s_window, s_shown, s_skipped, s_read_sum, s_decode_sum, s_push_sum;
static void reset_stats() {
    s_wait_sum = s_peak_ms = 0;
    s_window = millis();
    s_shown = s_skipped = s_read_sum = s_decode_sum = s_push_sum = 0;
}
static uint32_t s_epoch;
static uint8_t s_errors;
static bool s_frozen;
static uint32_t s_pause_ms;
static bool video_block(int16_t x, int16_t y, uint16_t w, uint16_t h, uint16_t *data)
{
    if (!data || !s_pixels || x < 0 || y < 0 || x+w > MP_W || y+h > MP_H) return false;
    for (unsigned row=0; row<h; ++row)
        memcpy(s_pixels + (y+row)*MP_W+x, data+row*w, w*2u);
    return true;
}

// Private decoder context: never mutate the music cover decoder's callbacks.
struct VideoInput { size_t pos; };
static size_t video_read(JDEC *jd, uint8_t *buf, size_t len) {
    VideoInput *in = static_cast<VideoInput*>(jd->device);
    if (len > s_bytes-in->pos) len = s_bytes-in->pos;
    if (buf) memcpy(buf, s_jpg+in->pos, len);
    in->pos += len;
    return len;
}
static int video_write(JDEC *, void *bitmap, JRECT *r) {
    return video_block(r->left, r->top, r->right-r->left+1, r->bottom-r->top+1,
                       static_cast<uint16_t*>(bitmap)) ? 1 : 0;
}
static void decode_video() {
    if (s_clip.format == MEDIA_FMT_RAW565) {
        const uint32_t t = millis();
        s_ok = media_store_read(s_raw_offset, s_pixels, s_bytes);
        s_read_ms = millis()-t;
        s_decode_ms = 0;
        return;
    }
    static uint8_t work[WP_JPEG_WORKSPACE] __attribute__((aligned(4)));
    JDEC jd = {};
    VideoInput in = {};
    const uint32_t t = millis();
    s_ok = jd_prepare(&jd, video_read, work, sizeof(work), &in) == JDR_OK &&
           jd.width == MP_W && jd.height == MP_H && jd_decomp(&jd, video_write, 0) == JDR_OK;
    s_decode_ms = millis()-t;
}
static void video_worker(void *) {
    for (;;) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        if (s_mapped) copy_strip();
        else decode_video();
        xSemaphoreGive(s_done);
    }
}
static bool finish_video(TickType_t wait) {
    if (s_pending && xSemaphoreTake(s_done, wait) != pdTRUE) return false;
    s_pending = false;
    return true;
}
static bool read_video(uint16_t idx)
{
    if (s_clip.format == MEDIA_FMT_RAW565) {
        if (!s_mapped && !s_pixels) s_pixels = (uint16_t*)heap_caps_malloc(MP_W*MP_H*2u, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        s_bytes = MP_W*MP_H*2u;
        s_raw_offset = MEDIA_WPAK_HEADER + s_clip.frames*4u + idx*s_bytes;
        return (s_mapped || s_pixels) && idx < s_clip.frames && s_raw_offset + s_bytes <= s_clip.total;
    }
    uint32_t start = millis();
    uint8_t offsets[8];
    bool last = idx + 1 == s_clip.frames;
    if (!media_store_read(MEDIA_WPAK_HEADER + idx*4u, offsets, last ? 4 : 8)) return false;
    uint32_t a = rd_u32(offsets), b = last ? s_clip.payload_len : rd_u32(offsets+4);
    if (a < s_clip.frames*4u || b <= a || b > s_clip.payload_len || b-a > 65536u || b-a < 4) return false;
    if (!s_jpg) s_jpg = (uint8_t*)heap_caps_malloc(65536u, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_pixels) s_pixels = (uint16_t*)heap_caps_malloc(MP_W*MP_H*2u, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_jpg || !s_pixels || !media_store_read(MEDIA_WPAK_HEADER+a, s_jpg, b-a)) return false;
    if (s_jpg[0]!=0xff || s_jpg[1]!=0xd8 || s_jpg[b-a-2]!=0xff || s_jpg[b-a-1]!=0xd9) return false;
    s_bytes = b-a;
    s_read_ms = millis()-start;
    return true;
}
static void prepare_video(uint32_t slot) {
    s_target = slot;
    s_ok = false;
    if (!read_video(slot % s_clip.frames)) return;
    if (s_mapped) { s_ok = true; return; } // offset validated; stream at presentation time
    if (!parallel_video()) { decode_video(); return; }
    s_pending = true;
    xTaskNotifyGive(s_worker);
}
static void stream_raw() {
    const uint8_t *src = s_mapped + s_raw_offset;
    s_copy_us = s_wait_us = 0;
    s_strip_src = src;
    s_strip_dst = s_raw;
    copy_strip();
    for (unsigned i=0; i<MP_STRIP_COUNT; ++i) {
        uint16_t *ready = (i & 1u) ? s_out : s_raw;
        const bool more = i+1 < MP_STRIP_COUNT;
        if (more) {
            s_strip_src = src + (i+1)*MP_STRIP_RGB_BYTES;
            s_strip_dst = (i & 1u) ? s_raw : s_out;
            s_pending = true;
            xTaskNotifyGive(s_worker);
        }
        tft.pushImage(0, i*MP_STRIP_ROWS, MP_W, MP_STRIP_ROWS, ready);
        if (more) {
            const uint32_t t = micros();
            finish_video(portMAX_DELAY); // next strip complete before swapping roles
            s_wait_us += micros()-t;
        }
    }
}
static void present_video(uint32_t next) {
    uint32_t readMs = s_read_ms, decodeMs = s_decode_ms;
    uint16_t *ready = s_pixels;
    if (!s_mapped && parallel_video()) {
        s_pixels = s_front;
        s_front = ready;
        prepare_video(next);
    }
    const uint32_t t = millis();
    if (s_mapped) {
        stream_raw();
        readMs = (s_copy_us+500)/1000;
        decodeMs = 0;
        s_wait_sum += s_wait_us;
    } else tft.pushImage(0,0,MP_W,MP_H,ready);
    const uint32_t pushMs = millis()-t;
    if (pushMs > s_peak_ms) s_peak_ms = pushMs;
    s_last_cost = s_mapped ? pushMs : readMs + decodeMs + pushMs;
    ++s_shown;
    s_read_sum += readMs; s_decode_sum += decodeMs; s_push_sum += pushMs;
    const uint32_t elapsed = millis()-s_window;
    if (elapsed >= 5000) {
        LOGI("[video] target=%u fps=%.1f skip=%lu read=%lu decode=%lu push=%lu ms parallel=%d\n",
             (unsigned)s_clip.fps, s_shown*1000.0/elapsed, (unsigned long)s_skipped,
             (unsigned long)(s_read_sum/s_shown), (unsigned long)(s_decode_sum/s_shown),
             (unsigned long)(s_push_sum/s_shown), parallel_video());
        if (s_mapped) LOGI("[video] mmap16 wait=%lu us/frame peak=%lu ms\n",
                           (unsigned long)(s_wait_sum/s_shown), (unsigned long)s_peak_ms);
        reset_stats();
    }
    if (s_mapped || !parallel_video()) prepare_video(next);
}
static void release_reader() {
    finish_video(portMAX_DELAY);
    if (s_mapped) media_store_unmap_raw();
    s_mapped = nullptr;
}
static bool start_video() {
    release_reader();
    if (!s_done) s_done = xSemaphoreCreateBinary();
    if (!s_worker && s_done && xTaskCreatePinnedToCore(video_worker,"wp_video",4096,
        nullptr,1,&s_worker,0) != pdPASS) s_worker = nullptr;
    if (s_clip.format == MEDIA_FMT_RAW565 && s_worker) s_mapped = media_store_map_raw();
    if (!read_video(0)) { release_reader(); return false; }
    if (s_mapped) {
        s_ok = true;
        s_read_ms = s_decode_ms = 0;
        LOGI("[video] decoder=raw565 path=mmap16 strips=%u\n", (unsigned)MP_STRIP_COUNT);
    } else {
        if (s_clip.format == MEDIA_FMT_RAW565) LOGILN("[video] raw565 path=frame fallback");
        decode_video();
        if (!s_ok) return false;
        if (s_worker && !s_front) s_front = (uint16_t*)heap_caps_malloc(MP_W*MP_H*2u, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    }
    if (!s_mapped) LOGI("[video] decoder=%s cpu=%uMHz first=%lums bytes=%lu\n",
         s_clip.format==MEDIA_FMT_RAW565 ? "raw565" : "fast2", (unsigned)getCpuFrequencyMhz(),
         (unsigned long)(s_read_ms+s_decode_ms), (unsigned long)s_bytes);
    reset_stats();
    s_epoch = millis();
    present_video(1);
    return true;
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
    release_reader(); // Never replace clip metadata while the reader owns it.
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

    s_errors = 0; s_frozen = false;
    if (!(video_format() ? start_video() : draw_frame(0))) {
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
    release_reader();
    s_running = false;
    s_drawn   = false;
}

void media_player_tick(bool paused)
{
    if (!s_loaded || !s_running) return;
    if (s_clip.kind != MEDIA_KIND_ANIM) return;
    if (s_clip.frames <= 1) return;

    uint32_t now = millis();

    if (video_format()) {
        if (paused) {
            if (!s_frozen) { s_pause_ms = now; s_frozen = true; }
            return;
        }
        if (s_frozen) { s_epoch += now - s_pause_ms; s_frozen = false; reset_stats(); }
        uint32_t slot = (uint32_t)((uint64_t)(now-s_epoch)*s_clip.fps / 1000u);
        if (slot < s_target || !finish_video(0)) return;
        // Show the ready frame even when late; skip only future work to avoid starvation.
        s_skipped += slot - s_target;
        const uint32_t period = s_clip.frames * 1000u;
        if (now-s_epoch >= period) {
            s_epoch += period;
            slot -= s_clip.frames*s_clip.fps;
        }
        if (s_ok) {
            s_errors = 0;
            present_video(slot+1);
        } else if (++s_errors >= 3) {
            LOGELN("[play] video playback stopped after 3 failures");
            media_player_stop();
        } else prepare_video(slot+1);
        return;
    }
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
