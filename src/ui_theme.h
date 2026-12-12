#ifndef __UI_THEME_H__
#define __UI_THEME_H__

#include <stdint.h>
#include "../firmware_config.h"
#include <stdbool.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UI_THEME_FADE_MS       600

#define UI_THEME_CAL_SAT_MIN          500
#define UI_THEME_CAL_SAT_MAX          1600
#define UI_THEME_CAL_LIGHT_MIN        500
#define UI_THEME_CAL_LIGHT_MAX        1600
#define UI_THEME_CAL_GAMMA_MIN        600
#define UI_THEME_CAL_GAMMA_MAX        1400
#define UI_THEME_CAL_GAIN_MIN         700
#define UI_THEME_CAL_GAIN_MAX         1300

typedef struct {
    int16_t sat;
    int16_t light;
    int16_t gamma;
    int16_t gain_r;
    int16_t gain_g;
    int16_t gain_b;
} ui_theme_cal_t;

/* 在 beken_ui_init() 之后、首次 lv_refr_now() 之前调用。 */

void ui_theme_init(lv_obj_t *ear2, lv_obj_t *level);

void ui_theme_set_rgb(uint32_t rgb, uint32_t duration_ms);

uint32_t ui_theme_get_rgb(void);

void ui_theme_set_cal(const ui_theme_cal_t *cal);

void ui_theme_get_cal(ui_theme_cal_t *out);

void ui_theme_save_rgb(uint32_t rgb);

void ui_theme_save_cal(ui_theme_cal_t *cal);

uint32_t ui_theme_map_rgb(uint32_t srgb);

#ifdef __cplusplus
}
#endif

#endif
