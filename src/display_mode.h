#ifndef __DISPLAY_MODE_H__
#define __DISPLAY_MODE_H__

#include <Arduino.h>
#include <stdint.h>
#include <stdbool.h>

typedef enum {
    DISP_BATT        = 0,
    DISP_WALL_STATIC = 1,
    DISP_WALL_ANIM   = 2,
    DISP_MEDIA       = 3,
} disp_mode_t;

void display_mode_init(void);

void display_mode_apply_initial(void);

disp_mode_t display_mode_get(void);

/* 可在 BLE 回调调用；仅提交请求，不绘制。 */

bool display_mode_request(disp_mode_t m);

bool display_mode_toggle_wall(void);

bool display_mode_auto_media(void);

/* 仅在主循环立即切换，会访问 LVGL 和 SPI。 */

bool display_mode_set_now(disp_mode_t m, char *msg, size_t msg_len);

void display_mode_tick(bool app_sleeping);

bool display_mode_on_media(void);

/* 壁纸独占屏幕时停跑 LVGL 定时器，并丢弃 flush 像素。 */

bool display_mode_owns_screen(void);

bool display_mode_wall_pinned(void);

const char *display_mode_tag(void);

#endif
