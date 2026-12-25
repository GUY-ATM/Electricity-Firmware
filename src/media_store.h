#ifndef __MEDIA_STORE_H__
#define __MEDIA_STORE_H__

#include <Arduino.h>
#include <stdint.h>
#include <stdbool.h>

/* 分区名须与 partitions.csv 一致。 */
#define MEDIA_PART_LABEL        "anim"

#define MEDIA_HEADER_SECTOR     0x1000u

#define MEDIA_HEADER_MAGIC      0x4D4E4142u
#define MEDIA_HEADER_VERSION    1
#define MEDIA_HEADER_COMMITTED  0x5Au

#define MEDIA_WPAK_HEADER       32u

typedef enum {
    MEDIA_KIND_STATIC = 0,
    MEDIA_KIND_ANIM   = 1,
    MEDIA_KIND_BOOT   = 2,
} media_kind_t;

typedef enum {
    MEDIA_FMT_I4     = 1,
    MEDIA_FMT_I8     = 2,
    MEDIA_FMT_RGB565 = 3,
    MEDIA_FMT_JPEG   = 4, // One baseline JPEG per payload-relative index
    MEDIA_FMT_RAW565 = 5, // Indexed, fixed-size little-endian RGB565 video (not RLE)

} media_fmt_t;

typedef struct {
    bool     valid;
    uint8_t  kind;
    uint8_t  format;
    uint16_t width;
    uint16_t height;
    uint16_t fps;
    uint16_t frames;
    uint32_t total;
    uint32_t payload_len;
    uint32_t crc32;
} media_clip_t;

typedef void (*media_event_cb_t)(const char *state, uint32_t got, uint32_t total, const char *msg);

/* 在 display_mode_init() 之前验证分区数据。 */

#define MEDIA_VIDEO_FRAMES 2048u
uint32_t media_store_capacity(void);
bool media_store_init(void);

const media_clip_t *media_store_clip(void);

bool media_store_read(uint32_t rel, void *dst, uint32_t len);
// Player-only mapping, relative to WPAK byte zero. Release after the reader stops.
const uint8_t *media_store_map_raw(void);
void media_store_unmap_raw(void);

void media_store_set_event_cb(media_event_cb_t cb);

/* 开始上传会立即作废旧数据。 */

bool media_store_upload_begin(uint32_t total_len, char *msg, size_t msg_len, bool wifi = false);

void media_store_upload_abort(const char *why);

/* 从 BLE 回调线程提交分片。 */

bool media_store_upload_chunk(uint32_t off, const uint8_t *data, uint32_t len);

bool     media_store_upload_active(void);
uint32_t media_store_upload_got(void);
uint32_t media_store_upload_total(void);

/* 在 loop 中推进上传状态机。 */

// Main loop only. 0 = waiting for erase, 1 = written, -1 = failure.
int media_store_write_page(const uint8_t *data, uint32_t len);
void media_store_tick(void);

void media_store_set_erase_paused(bool paused);

uint32_t media_crc32(uint32_t crc, const void *data, size_t len);

#endif
