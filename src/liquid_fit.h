#ifndef __LIQUID_FIT_H__
#define __LIQUID_FIT_H__

#include <stdbool.h>
#include "../firmware_config.h"
#include <stdint.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {

    LIQUID_FIT_SHELL = 0,

    LIQUID_FIT_GAP = 1,
} liquid_fit_t;

#define LIQUID_FIT_TAG_SHELL "shell"
#define LIQUID_FIT_TAG_GAP   "gap"

#define LIQUID_FIT_CODE_SHELL "s"
#define LIQUID_FIT_CODE_GAP   "g"

/* 在 beken_ui_init() 之后、首次 lv_refr_now() 之前调用。 */

void liquid_fit_init(lv_obj_t *between, lv_obj_t *black);

liquid_fit_t liquid_fit_set(liquid_fit_t mode);

liquid_fit_t liquid_fit_get(void);

const char *liquid_fit_tag(liquid_fit_t mode);

const char *liquid_fit_code(liquid_fit_t mode);

bool liquid_fit_parse(const char *tag, liquid_fit_t *out);

#ifdef __cplusplus
}
#endif

#endif
