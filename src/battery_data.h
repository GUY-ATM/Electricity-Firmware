#ifndef __BATTERY_DATA_H__
#define __BATTERY_DATA_H__

#include <Arduino.h>
#include "../firmware_config.h"
#include <stdint.h>
#include <stdbool.h>

#include "fw_edition.h"

#ifdef __cplusplus
extern "C" {
#endif

/* WiFi 凭证缓冲大小（包含结尾 NUL）；不内置默认凭证。 */

#define BATTERY_WIFI_SSID_MAX   33
#define BATTERY_WIFI_PASS_MAX   65

#define BATTERY_POLL_INTERVAL_MIN_MS  1000UL
#define BATTERY_POLL_INTERVAL_MAX_MS  43200000UL

/* WiFi 重试窗口须短于空闲休眠时长。 */

#define BATTERY_CAPACITY_KWH_MIN  20.0f
#define BATTERY_CAPACITY_KWH_MAX  500.0f

#define BATTERY_FETCH_MIN_GAP_MS   3000000UL
#define BATTERY_SKIP_MAX_BOOTS     20

#define BATTERY_WIFI_RETRY_MS     10000UL

#define BATTERY_HTTP_BUF_SIZE     1024

typedef struct {
    float quantity;
    int   percent;
    int   days;
    bool  valid;
    char  unit[8];
    char  raw_text[BATTERY_HTTP_BUF_SIZE];
} battery_data_t;

/* 电量回调在 LVGL 定时器上下文执行，可操作 UI。 */
typedef void (*battery_data_cb_t)(const battery_data_t *data);

void battery_data_init(battery_data_cb_t cb);

void battery_data_tick(void);
void battery_data_resume_sta(void);

bool battery_data_fetch_now(void);

void battery_data_set_poll_interval(uint32_t ms);

uint32_t battery_data_get_poll_interval(void);

void battery_data_set_room(int building, int floor, int room);

void battery_data_set_capacity_kwh(float kwh);

float battery_data_get_capacity_kwh(void);

/* 可在 BLE 回调调用；实际 WiFi 操作在 loop 中执行。 */

bool battery_data_set_wifi(const char *ssid, const char *pass);

bool battery_data_get_wifi_ssid(char *out, size_t out_len);

bool battery_data_is_sleeping(void);

void battery_data_note_activity(void);

#ifdef __cplusplus
}
#endif

#endif
