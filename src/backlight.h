#ifndef __BACKLIGHT_H__
#define __BACKLIGHT_H__

#include <Arduino.h>
#include <stdbool.h>

/* 屏幕背光使能由固件控制；TFT_eSPI 不得定义 TFT_BL。 */

#define BL_PIN 47

/* 在 tft.init() 前拉低背光引脚。 */

void backlight_gpio_off_raw(void);

/* 在 tft.init() 后接管背光；LEDC 不可用时退化为开关。 */

bool backlight_init(void);

void backlight_set(int percent);

void backlight_set_now(int percent);

void backlight_toggle(void);

void backlight_set_wake_prepare_cb(void (*cb)(void));

bool backlight_is_off(void);

void backlight_wake(void);

/* 每轮 loop 调用，推进背光渐变。 */
void backlight_tick(void);

int backlight_get(void);

#endif
