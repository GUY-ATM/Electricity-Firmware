/* 灯珠走 RMT，按 24 位 GRB 发送，无独立 W 通道。 */

#ifndef __AMBIENT_LIGHT_H__
#define __AMBIENT_LIGHT_H__

#include <Arduino.h>
#include "../firmware_config.h"
#include <stdint.h>
#include <stdbool.h>

#define AMB_GPIO                7

#define AMB_COUNT               6

#define AMB_SELFTEST            0

#define AMB_BOOTCHECK           0
#define AMB_BOOTCHECK_MS        800

#define AMB_DUTY_MAX            0.25f

#define AMB_DUTY_GAMMA          0.40f

#define AMB_MA_BUDGET           120.0f

#define AMB_BRIGHT_FADE_MS      300

#define AMB_FADE_IN_MS          800
#define AMB_FADE_OUT_MS         600

#define AMB_BREATHE_MS          6000
#define AMB_BREATHE_AMP         0.0f

#define AMB_FLOW_SPAN           6.0f

/* 可调范围须与 App 的 BleProtocol 一致。 */
#define AMB_FLOW_AMP_MIN        0
#define AMB_FLOW_AMP_MAX        60
#define AMB_FLOW_MS_MIN         1500
#define AMB_FLOW_MS_MAX         6000
#define AMB_HUE_DEG_MIN         0
#define AMB_HUE_DEG_MAX         40

#define AMB_HUE_LEAD            0.9f

#define AMB_SLEW                0.18f

#define AMB_MIN_GAP_MS          26

#define AMB_SAMPLE_STEP         3

#define AMB_SAT_BOOST           0.35f

#define AMB_VALUE_NORM          0.92f

#ifdef __cplusplus
extern "C" {
#endif

void ambient_light_begin(void);

/* 主循环每轮调用一次。 */

void ambient_light_tick(bool on);

void ambient_light_feed_cover(const uint16_t *rgb565, int w, int h);

void ambient_light_debug_print(void);

void ambient_light_set_bright(int pct);

int ambient_light_get_bright(void);

void ambient_light_set_flow_amp(int pct);
int  ambient_light_get_flow_amp(void);

void ambient_light_set_flow_ms(int ms);
int  ambient_light_get_flow_ms(void);

void ambient_light_set_hue_deg(int deg);
int  ambient_light_get_hue_deg(void);

void ambient_light_set_reverse(bool rev);
bool ambient_light_get_reverse(void);

#ifdef __cplusplus
}
#endif

#endif
