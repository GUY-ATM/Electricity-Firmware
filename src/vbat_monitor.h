#ifndef __VBAT_MONITOR_H__
#define __VBAT_MONITOR_H__

#include <Arduino.h>
#include "../firmware_config.h"
#include <stdint.h>
#include <stdbool.h>

#define VBAT_ADC_PIN            5

/* BAT+ -- R1 (10k) -- GPIO5 -- R7 (15k) -- GND；4.20 V 对应 2.52 V。 */
#define VBAT_R_TOP_OHM          10000.0f
#define VBAT_R_BOTTOM_OHM       15000.0f

#define VBAT_INNER              6
#define VBAT_TRIM               1

#define VBAT_BURSTS             5
#define VBAT_BURST_GAP_MS       3

#define VBAT_MIN_VALID_MV       2500

#define VBAT_HIST_N             3

#define VBAT_GLITCH_MV          600

/* 在 Serial.begin() 后初始化 ADC。 */

void vbat_init(void);

void vbat_tick(void);

int vbat_get_mv(void);

int vbat_get_percent(void);

bool vbat_is_valid(void);

#endif
