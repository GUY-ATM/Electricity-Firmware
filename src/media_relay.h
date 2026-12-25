#ifndef __MEDIA_RELAY_H__
#define __MEDIA_RELAY_H__

#include <Arduino.h>
#include <stdint.h>
#include <stdbool.h>

class BLEServer;

#define MEDIA_SERVICE_UUID      "0000fff0-0000-1000-8000-00805f9b34fb"
#define MEDIA_CHAR_CMD_UUID     "0000fff1-0000-1000-8000-00805f9b34fb"
#define MEDIA_CHAR_EVENT_UUID   "0000fff2-0000-1000-8000-00805f9b34fb"
#define MEDIA_CHAR_REPORT_UUID  "0000fff3-0000-1000-8000-00805f9b34fb"
#define MEDIA_CHAR_STATE_UUID   "0000fff4-0000-1000-8000-00805f9b34fb"

#define MEDIA_STATE_MAX         208

#define MEDIA_COVER_MAX         (12 * 1024)

#define MEDIA_COVER_TIMEOUT_MS  5000UL

#define MEDIA_TEXT_MAX          (16 * 1024)

#define MEDIA_TEXT_PAL_COLORS   16

#define MEDIA_OP_STATE          0x80
#define MEDIA_OP_COVER          0x81
#define MEDIA_OP_TEXT           0x82

#define MEDIA_OP_RELAY_OFF      0x83

#define MEDIA_OP_PLAY_PAUSE     0x01
#define MEDIA_OP_NEXT           0x02
#define MEDIA_OP_PREV           0x03

#define MEDIA_OP_REQUEST_STATE  0x10

#define MEDIA_FLAG_CAN_NEXT     0x01
#define MEDIA_FLAG_CAN_PREV     0x02
#define MEDIA_FLAG_HAS_ART      0x04
#define MEDIA_FLAG_NO_SESSION   0x08

#define MEDIA_OP_RESEND_ART     0x11

#define MEDIA_OP_CAPS           0x12

#define MEDIA_CAP_TEXT_HOLD     0x01

/* holdMs 自 START 到达时开始计时。 */

#define MEDIA_CAP_TEXT_DEADLINE 0x02

/* 在 ble_bridge_init() 之后注册媒体服务。 */

bool media_relay_attach(BLEServer *server);

/* 在 battery_data_init() 之前预留缓冲。 */

void media_relay_reserve(void);

/* 每轮仅调用一次，且须在 display_mode_tick() 之前。 */

void media_relay_tick(void);

void media_relay_on_connect(uint16_t conn_id);

void media_relay_on_disconnect(uint16_t conn_id);

const char *media_relay_state(size_t *len);

const uint8_t *media_relay_cover(size_t *len, uint16_t *w, uint16_t *h);

uint32_t media_relay_cover_crc(void);

bool media_relay_playback(int *st, int *pos, int *dur, int *vol);

bool media_relay_progress(int *pos_ms, int *dur_ms, uint32_t *rx_ms);

bool media_relay_phone_alive(uint32_t timeout_ms);
/* 即使停止和重开落在同一轮主循环内，也能识别会话边界。 */
uint32_t media_relay_session_id(void);

bool media_relay_any_link(void);

const uint8_t *media_relay_text(size_t *len, uint16_t *x, uint16_t *y,
                               uint16_t *w, uint16_t *h, uint8_t *bpp,
                               const uint16_t **pal);

uint32_t media_relay_text_crc(void);

bool media_relay_has_text(void);

bool media_relay_take_relay_off(void);

bool media_relay_send_cmd(uint8_t opcode);

bool media_relay_no_content(void);

void media_relay_stats(char *buf, size_t len);

#endif
