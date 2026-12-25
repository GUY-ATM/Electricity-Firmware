#include "media_store.h"
#include "fw_log.h"

#include <esp_partition.h>
#include <string.h>

static const esp_partition_t *s_part = NULL;
static uint32_t s_part_size = 0;

static uint32_t s_capacity = 0;
uint32_t media_store_capacity(void) { return s_capacity; }

static media_clip_t s_clip;

typedef enum {
    UP_IDLE = 0,
    UP_RX,
    UP_VERIFY,
} up_state_t;

static up_state_t s_up = UP_IDLE;
static uint32_t   s_up_total   = 0;
static uint32_t   s_up_got     = 0;
static uint32_t   s_up_erased  = 0;
static uint32_t   s_up_last_ms = 0;
static uint32_t   s_up_emit_ms = 0;

static bool       s_erase_paused = false;

#define UP_EMIT_INTERVAL_MS  250u

/* 按接收进度限制提前擦除窗口，避免长期占用 Flash。 */
#define ERASE_LOOKAHEAD   (48u * 1024u)

#define ERASE_PER_TICK    2u

#define UP_TIMEOUT_MS     15000u

static media_event_cb_t s_event_cb = NULL;

static uint8_t s_wbuf[256 + 8] __attribute__((aligned(4)));

static uint8_t s_crc_buf[4096] __attribute__((aligned(4)));

static uint32_t s_crc_table[256];
static bool     s_crc_ready = false;

static void crc_build_table(void)
{
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++) {
            c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
        }
        s_crc_table[i] = c;
    }
    s_crc_ready = true;
}

uint32_t media_crc32(uint32_t crc, const void *data, size_t len)
{
    if (!s_crc_ready) crc_build_table();
    const uint8_t *p = (const uint8_t *)data;
    uint32_t c = crc ^ 0xFFFFFFFFu;
    while (len--) {
        c = s_crc_table[(c ^ *p++) & 0xFF] ^ (c >> 8);
    }
    return c ^ 0xFFFFFFFFu;
}

static inline uint16_t rd_u16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static inline uint32_t rd_u32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void wr_u32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

static void emit(const char *state, const char *msg)
{
    if (s_event_cb != NULL) {
        s_event_cb(state, s_up_got, s_up_total, msg ? msg : "");
    }
}

typedef struct {
    uint32_t magic;
    uint8_t  version;
    uint8_t  state;
    uint8_t  kind;
    uint8_t  format;
    uint16_t width;
    uint16_t height;
    uint16_t fps;
    uint16_t frames;
    uint32_t total;
    uint32_t crc32;
    uint32_t stamp;
} banm_header_t;

static bool header_read(banm_header_t *h)
{
    if (s_part == NULL) return false;
    if (esp_partition_read(s_part, 0, h, sizeof(*h)) != ESP_OK) return false;
    return h->magic == MEDIA_HEADER_MAGIC &&
           h->version == MEDIA_HEADER_VERSION &&
           h->state == MEDIA_HEADER_COMMITTED;
}

static bool header_write(const banm_header_t *h)
{
    if (s_part == NULL) return false;
    /* 写新头之前先擦除整个头扇区。 */
    if (esp_partition_erase_range(s_part, 0, MEDIA_HEADER_SECTOR) != ESP_OK) {
        LOGELN("[media] 头扇区擦除失败");
        return false;
    }
    if (esp_partition_write(s_part, 0, h, sizeof(*h)) != ESP_OK) {
        LOGELN("[media] 头写入失败");
        return false;
    }
    return true;
}

static bool parse_wpak(media_clip_t *out, bool verify_crc)
{
    uint8_t hdr[MEDIA_WPAK_HEADER];
    if (esp_partition_read(s_part, MEDIA_HEADER_SECTOR, hdr, sizeof(hdr)) != ESP_OK) {
        return false;
    }
    if (memcmp(hdr, "WPAK", 4) != 0) {
        LOGVLN("[media] 数据区没有 WPAK 头");
        return false;
    }
    if (hdr[4] != 2) {
        LOGE("[media] WPAK 版本 %u 不支持（只认 2）\n", (unsigned)hdr[4]);
        return false;
    }

    uint8_t  kind   = hdr[5];
    uint8_t  format = hdr[6];
    uint16_t w      = rd_u16(hdr + 8);
    uint16_t h      = rd_u16(hdr + 10);
    uint16_t fps    = rd_u16(hdr + 12);
    uint16_t frames = rd_u16(hdr + 14);
    uint32_t plen   = rd_u32(hdr + 16);
    uint32_t pcrc   = rd_u32(hdr + 20);
    uint32_t total  = MEDIA_WPAK_HEADER + plen;

    if (w != 172 || h != 320) {
        LOGE("[media] 尺寸 %ux%u 与屏幕不符\n", (unsigned)w, (unsigned)h);
        return false;
    }
    if (format < MEDIA_FMT_I4 || format > MEDIA_FMT_RAW565) {
        LOGV("[media] 未知格式码 %u\n", (unsigned)format);
        return false;
    }
    if (frames == 0 || frames > (format == MEDIA_FMT_JPEG ? MEDIA_VIDEO_FRAMES : 512u)) {
        LOGV("[media] 帧数 %u 不合理\n", (unsigned)frames);
        return false;
    }
    if (plen > s_capacity - MEDIA_WPAK_HEADER || (verify_crc && total != s_up_total)) return false;
    if (format == MEDIA_FMT_RAW565) {
        const uint32_t stride = 172u*320u*2u;
        const uint32_t table = frames*4u;
        if (kind != MEDIA_KIND_ANIM || fps < 1 || fps > 30 || plen != table + frames*stride ||
            table > sizeof(s_crc_buf) || esp_partition_read(s_part, MEDIA_HEADER_SECTOR + MEDIA_WPAK_HEADER,
                                                            s_crc_buf, table) != ESP_OK) return false;
        for (uint32_t i=0; i<frames; ++i)
            if (rd_u32(s_crc_buf+i*4u) != table+i*stride) return false;
    }
    if (format == MEDIA_FMT_JPEG) {
        const uint32_t table = frames * 4u;
        if (kind != MEDIA_KIND_ANIM || fps < 1 || fps > 24 || plen <= table) return false;
        // The 8 KiB index can span two CRC buffer reads. Carry the previous offset across blocks.
        uint32_t prev = 0;
        for (uint32_t pos = 0; pos < table; ) {
            uint32_t n = table - pos;
            if (n > sizeof(s_crc_buf)) n = sizeof(s_crc_buf);
            if (esp_partition_read(s_part, MEDIA_HEADER_SECTOR + MEDIA_WPAK_HEADER + pos,
                                   s_crc_buf, n) != ESP_OK) return false;
            for (uint32_t j = 0; j < n; j += 4) {
                const uint32_t cur = rd_u32(s_crc_buf+j);
                if (cur >= plen || (pos+j == 0 ? cur != table :
                    (cur <= prev || cur-prev < 4 || cur-prev > 65536u))) return false;
                prev = cur;
            }
            pos += n;
        }
        if (plen-prev < 4 || plen-prev > 65536u) return false;
    }
    if (total > s_capacity) {
        LOGV("[media] 数据 %lu 字节超出分区容量 %lu\n",
             (unsigned long)total, (unsigned long)s_capacity);
        return false;
    }

    if (kind == MEDIA_KIND_ANIM && plen < (uint32_t)frames * 4u) {
        LOGVLN("[media] 帧偏移表放不下");
        return false;
    }
    if (kind == MEDIA_KIND_STATIC && frames != 1) {
        LOGV("[media] 静态图却有 %u 帧，忽略多余帧\n", (unsigned)frames);
    }

    if (verify_crc) {
        uint32_t crc = 0;
        uint32_t left = plen;
        uint32_t off = MEDIA_WPAK_HEADER;
        while (left > 0) {
            uint32_t n = left > sizeof(s_crc_buf) ? sizeof(s_crc_buf) : left;
            if (esp_partition_read(s_part, MEDIA_HEADER_SECTOR + off, s_crc_buf, n) != ESP_OK) {
                LOGELN("[media] 校验时读取失败");
                return false;
            }
            crc = media_crc32(crc, s_crc_buf, n);
            off  += n;
            left -= n;
        }
        if (crc != pcrc) {
            LOGE("[media] CRC 不符: 算出 %08lX, 头里 %08lX\n",
                 (unsigned long)crc, (unsigned long)pcrc);
            return false;
        }
        LOGVLN("[media] CRC 校验通过");
    }

    out->valid       = true;
    out->kind        = kind;
    out->format      = format;
    out->width       = w;
    out->height      = h;
    out->fps         = fps;
    out->frames      = frames;
    out->total       = total;
    out->payload_len = plen;
    out->crc32       = pcrc;
    return true;
}

bool media_store_init(void)
{
    s_clip.valid = false;
    s_up = UP_IDLE;

    s_part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA,
                                      ESP_PARTITION_SUBTYPE_ANY, MEDIA_PART_LABEL);
    if (s_part == NULL) {
        LOGELN("[media] 找不到分区 \"anim\" —— 检查 partitions.csv 是否生效、"
               "Tools -> Flash Size 是否设成 16MB");
        return false;
    }

    s_part_size = s_part->size;
    if (s_part_size <= MEDIA_HEADER_SECTOR) {
        LOGV("[media] 分区太小: %lu 字节\n", (unsigned long)s_part_size);
        s_part = NULL;
        return false;
    }
    s_capacity = s_part_size - MEDIA_HEADER_SECTOR;

    LOGV("[media] 分区 \"%s\" %lu 字节, 数据区 %lu 字节\n",
         s_part->label, (unsigned long)s_part_size, (unsigned long)s_capacity);

    banm_header_t h;
    if (!header_read(&h)) {
        LOGVLN("[media] 还没有已提交的壁纸数据（首次使用属正常）");
        return false;
    }

    if (!parse_wpak(&s_clip, false)) {

        LOGVLN("[media] 已提交的数据无法解析，作废");
        esp_partition_erase_range(s_part, 0, MEDIA_HEADER_SECTOR);
        s_clip.valid = false;
        return false;
    }

    LOGI("[media] 已有壁纸: %s, %u 帧, %u fps, 格式 %u, %lu KB\n",
         s_clip.kind == MEDIA_KIND_ANIM ? "动态" : "静态",
         (unsigned)s_clip.frames, (unsigned)s_clip.fps,
         (unsigned)s_clip.format,
         (unsigned long)(s_clip.total / 1024));
    return true;
}

const media_clip_t *media_store_clip(void)
{
    return &s_clip;
}

static esp_partition_mmap_handle_t s_map_handle;
static const void *s_map_base = nullptr;
const uint8_t *media_store_map_raw(void)
{
    if (!s_part || !s_clip.valid || s_clip.format != MEDIA_FMT_RAW565 ||
        s_up != UP_IDLE || !s_clip.total || s_clip.total > s_capacity) return nullptr;
    if (!s_map_base) {
        const void *base = nullptr;
        if (esp_partition_mmap(s_part, MEDIA_HEADER_SECTOR, s_clip.total,
                               ESP_PARTITION_MMAP_DATA, &base, &s_map_handle) != ESP_OK) return nullptr;
        s_map_base = base;
    }
    return static_cast<const uint8_t *>(s_map_base);
}
void media_store_unmap_raw(void)
{
    if (s_map_base) esp_partition_munmap(s_map_handle);
    s_map_base = nullptr;
}

bool media_store_read(uint32_t rel, void *dst, uint32_t len)
{
    if (s_part == NULL || !s_clip.valid) return false;
    if (rel > s_clip.total || len > s_clip.total - rel) return false;
    return esp_partition_read(s_part, MEDIA_HEADER_SECTOR + rel, dst, len) == ESP_OK;
}

void media_store_set_event_cb(media_event_cb_t cb)
{
    s_event_cb = cb;
}

static bool s_wifi_upload = false;

bool media_store_upload_begin(uint32_t total_len, char *msg, size_t msg_len, bool wifi)
{
    if (s_part == NULL) {
        if (msg && msg_len) snprintf(msg, msg_len, "no partition");
        return false;
    }
    if (total_len < MEDIA_WPAK_HEADER + 64u) {
        if (msg && msg_len) snprintf(msg, msg_len, "too small");
        return false;
    }
    if (total_len > s_capacity) {
        if (msg && msg_len) snprintf(msg, msg_len, "too big (%lu > %lu)",
                                     (unsigned long)total_len, (unsigned long)s_capacity);
        return false;
    }

    s_clip.valid = false;
    if (esp_partition_erase_range(s_part, 0, MEDIA_HEADER_SECTOR) != ESP_OK) {
        if (msg && msg_len) snprintf(msg, msg_len, "erase hdr failed");
        return false;
    }

    s_wifi_upload = wifi;
    s_up          = UP_RX;
    s_up_total    = total_len;
    s_up_got      = 0;
    s_up_erased   = 0;
    s_up_last_ms  = millis();
    s_up_emit_ms  = millis();

    LOGV("[media] 开始接收 %lu 字节\n", (unsigned long)total_len);
    emit("begin", "");
    return true;
}

void media_store_upload_abort(const char *why)
{
    if (s_up == UP_IDLE) return;
    LOGI("[media] 上传中止: %s written=%lu/%lu erased=%lu idle=%lu ms\n", why ? why : "",
         (unsigned long)s_up_got, (unsigned long)s_up_total, (unsigned long)s_up_erased,
         (unsigned long)(millis()-s_up_last_ms));
    s_up = UP_IDLE;
    s_up_got = 0;

    emit("err", why ? why : "aborted");
}

/* BLE 回调只接收连续、已擦除且不越界的分片。 */

bool media_store_upload_chunk(uint32_t off, const uint8_t *data, uint32_t len)
{
    if (s_up != UP_RX || s_part == NULL) return false;
    if (len == 0 || len > 238) return false;
    if (off != s_up_got) return false;
    if (off + len > s_up_total) return false;
    if (off + len > s_up_erased) return false;

    /* Flash 写入须按 4 字节对齐，尾部用 0xFF 补齐。 */

    memcpy(s_wbuf, data, len);
    uint32_t wr = (len + 3u) & ~3u;
    if (wr > len) memset(s_wbuf + len, 0xFF, wr - len);

    if (s_up_got + wr > s_capacity) wr = len;

    esp_err_t err = esp_partition_write(s_part, MEDIA_HEADER_SECTOR + off, s_wbuf, wr);
    if (err != ESP_OK) {

        return false;
    }

    s_up_got += len;
    s_up_last_ms = millis();
    return true;
}

bool     media_store_upload_active(void) { return s_up != UP_IDLE; }
uint32_t media_store_upload_got(void)    { return s_up_got; }
uint32_t media_store_upload_total(void)  { return s_up_total; }

void media_store_set_erase_paused(bool paused) { s_erase_paused = paused; }

int media_store_write_page(const uint8_t *data, uint32_t len)
{
    if (s_up != UP_RX || !s_part || !len || len > 4096 || len > s_up_total - s_up_got) return -1;
    if (!s_wifi_upload) return -1;
    if (s_erase_paused) return 0;
    // Erase on demand. The first 4 KiB sector is metadata, not payload.
    if (s_up_got + len > s_up_erased) {
        const uint32_t off = MEDIA_HEADER_SECTOR + s_up_erased;
        const uint32_t block = 64u * 1024u;
        const uint32_t n = (off % block == 0 && s_up_total - s_up_erased >= block) ? block : 4096u;
        if (s_up_erased + n > s_capacity || esp_partition_erase_range(s_part, off, n) != ESP_OK) {
            LOGELN("[media] wifi erase failed");
            return -1;
        }
        s_up_erased += n;
    }
    if (esp_partition_write(s_part, MEDIA_HEADER_SECTOR + s_up_got, data, len) != ESP_OK) return -1;
    s_up_got += len;
    s_up_last_ms = millis();
    return 1;
}

void media_store_tick(void)
{
    if (s_up == UP_IDLE || s_part == NULL) return;

    // Wi-Fi tracks partial TCP reads and owns its own inactivity deadline.
    if (!s_wifi_upload && s_up == UP_RX && (uint32_t)(millis() - s_up_last_ms) > UP_TIMEOUT_MS) {
        media_store_upload_abort("timeout");
        return;
    }

    if (!s_wifi_upload && s_up == UP_RX && (uint32_t)(millis() - s_up_emit_ms) >= UP_EMIT_INTERVAL_MS) {
        s_up_emit_ms = millis();
        emit("rx", "");
    }

    if (!s_wifi_upload && s_up == UP_RX && !s_erase_paused) {
        uint32_t target = s_up_got + ERASE_LOOKAHEAD;
        if (target > s_up_total) target = s_up_total;

        target = (target + 4095u) & ~4095u;
        if (target > s_capacity) target = s_capacity & ~4095u;

        uint32_t budget = ERASE_PER_TICK;
        while (s_up_erased < target && budget-- > 0) {
            uint32_t chunk = target - s_up_erased;
            if (chunk > 4096u) chunk = 4096u;
            chunk = (chunk + 4095u) & ~4095u;
            if (esp_partition_erase_range(s_part,
                                          MEDIA_HEADER_SECTOR + s_up_erased,
                                          chunk) != ESP_OK) {
                LOGELN("[media] 擦除失败，判为存储错误");
                media_store_upload_abort("erase failed");
                return;
            }
            s_up_erased += chunk;
        }
    }

    if (s_up == UP_RX && s_up_got >= s_up_total) {
        s_up = UP_VERIFY;
        LOGV("[media] 已收满 %lu 字节，开始校验\n", (unsigned long)s_up_total);

        media_clip_t clip;
        memset(&clip, 0, sizeof(clip));
        if (!parse_wpak(&clip, true)) {
            media_store_upload_abort("crc/format");
            return;
        }

        banm_header_t h;
        memset(&h, 0, sizeof(h));
        h.magic   = MEDIA_HEADER_MAGIC;
        h.version = MEDIA_HEADER_VERSION;
        h.state   = MEDIA_HEADER_COMMITTED;
        h.kind    = clip.kind;
        h.format  = clip.format;
        h.width   = clip.width;
        h.height  = clip.height;
        h.fps     = clip.fps;
        h.frames  = clip.frames;
        h.total   = clip.total;
        h.crc32   = clip.crc32;
        h.stamp   = millis();

        if (!header_write(&h)) {
            media_store_upload_abort("commit failed");
            return;
        }

        s_clip = clip;
        s_up = UP_IDLE;
        LOGI("[media] 提交完成: %s %u 帧 %u fps 格式 %u\n",
             clip.kind == MEDIA_KIND_ANIM ? "动态" : "静态",
             (unsigned)clip.frames, (unsigned)clip.fps, (unsigned)clip.format);
        emit("ok", "");
    }
}
