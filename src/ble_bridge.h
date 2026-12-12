#ifndef __BLE_BRIDGE_H__
#define __BLE_BRIDGE_H__

#include <Arduino.h>
#include "../firmware_config.h"
#include <stdint.h>
#include <stdbool.h>

#define BLE_DEVICE_NAME   "XiaoE"

/* GATT UUID 须与 App 的 BleProtocol.kt 一致。 */

#define BLE_SERVICE_UUID        "0000b470-0000-1000-8000-00805f9b34fb"
#define BLE_CHAR_DATA_UUID      "0000b471-0000-1000-8000-00805f9b34fb"
#define BLE_CHAR_CMD_UUID       "0000b472-0000-1000-8000-00805f9b34fb"
#define BLE_CHAR_ACK_UUID       "0000b473-0000-1000-8000-00805f9b34fb"

#define BLE_CHAR_WP_UUID        "0000b474-0000-1000-8000-00805f9b34fb"
#define BLE_CHAR_WPSTAT_UUID    "0000b475-0000-1000-8000-00805f9b34fb"

/* 分片数据上限为 244 字节载荷减 6 字节包头，须与 App 一致。 */
#define BLE_WP_CHUNK_MAX        238

#define BLE_MTU_SIZE            247

typedef struct {
    float kwh;
    float percent;
    int   days;
} ble_battery_t;

typedef bool (*ble_command_cb_t)(const char *action, const char *value);

/* BLE 栈线程回调不得阻塞。 */

typedef void (*ble_activity_cb_t)(void);

void ble_bridge_set_activity_cb(ble_activity_cb_t cb);

typedef void (*ble_brightness_cb_t)(int percent);

#define BLE_COLOR_DEFAULT   UI_THEME_DEFAULT_RGB

/* 轮询间隔范围须与 battery_data.h 一致。 */

#define BLE_POLL_INTERVAL_MIN_MS      1000UL
#define BLE_POLL_INTERVAL_MAX_MS      43200000UL
#define BLE_POLL_INTERVAL_DEFAULT_MS  BATTERY_POLL_INTERVAL_MS

typedef void (*ble_color_cb_t)(uint32_t rgb);

#define BLE_CAL_ITEMS   6

typedef void (*ble_cal_cb_t)(int16_t *cal);

#define BLE_ROOM_BUILDING_MIN   1
#define BLE_ROOM_BUILDING_MAX   99
#define BLE_ROOM_FLOOR_MIN      1
#define BLE_ROOM_FLOOR_MAX      99
#define BLE_ROOM_NUMBER_MIN     1
#define BLE_ROOM_NUMBER_MAX     9999

void ble_bridge_init(ble_command_cb_t cmd_cb);

void ble_bridge_set_brightness_cb(ble_brightness_cb_t cb);

void ble_bridge_set_color_cb(ble_color_cb_t cb);

void ble_bridge_tick(void);

void ble_bridge_notify_battery(const ble_battery_t *data);

void ble_bridge_send_ack(const char *action, bool ok, const char *msg, bool pending = false);

void ble_bridge_notify_wp(const char *state, uint32_t got, uint32_t total, const char *msg);

bool ble_bridge_is_connected(void);

void ble_bridge_set_sleeping(bool sleeping);
bool ble_bridge_is_sleeping(void);

uint32_t ble_bridge_get_poll_interval(void);
int ble_bridge_get_brightness(void);

uint32_t ble_bridge_get_color(void);

void ble_bridge_set_color_cache(uint32_t rgb);

void ble_bridge_set_cal_cb(ble_cal_cb_t cb);

void ble_bridge_set_cal_cache(const int16_t *cal);

void ble_bridge_get_cal(int16_t *out);

#endif
