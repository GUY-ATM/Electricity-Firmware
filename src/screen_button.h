#ifndef __SCREEN_BUTTON_H__
#define __SCREEN_BUTTON_H__

#include <Arduino.h>
#include "../firmware_config.h"
#include <stdbool.h>

#define BTN_WALL_PIN        1
#define BTN_POWER_PIN       2

void screen_button_init(void);

/* 每轮轮询 GPIO1，推进消抖。 */

bool screen_button_wall_pressed(void);

/* 每轮轮询 GPIO2，推进消抖。 */

bool screen_button_power_pressed(void);

bool screen_button_wall_is_down(void);

#endif
