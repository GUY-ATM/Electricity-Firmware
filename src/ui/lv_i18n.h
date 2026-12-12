/*
 * Copyright (c) 2025 BekenCorp. All rights reserved.
 * 
 * This software is proprietary and confidential. No part of this software may be
 * reproduced, distributed, or transmitted in any form or by any means, including
 * photocopying, recording, or other electronic or mechanical methods, without the
 * prior written permission of BekenCorp, except in the case of brief quotations
 * embodied in critical reviews and certain other noncommercial uses permitted
 * by copyright law.
 * 
 * For permission requests, write to BekenCorp at armino_support@bekencorp.com.

 * Author: Beken LVGL Designer Tool
*/

#ifndef LV_I18N_H
#define LV_I18N_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdint.h>
#include <string.h>
#include "lvgl.h"
#include "beken_ui.h"

/* BEKEN_USER_CODE_BEGIN includes */

/* BEKEN_USER_CODE_END includes */

typedef enum {
    LV_I18N_PLURAL_TYPE_ZERO,
    LV_I18N_PLURAL_TYPE_ONE,
    LV_I18N_PLURAL_TYPE_TWO,
    LV_I18N_PLURAL_TYPE_FEW,
    LV_I18N_PLURAL_TYPE_MANY,
    LV_I18N_PLURAL_TYPE_OTHER,
    _LV_I18N_PLURAL_TYPE_NUM,
} lv_i18n_plural_type_t;

typedef struct {
    const char * locale_name;
    uint8_t locale_index;
    const char * * singulars;
    const char * * plurals[_LV_I18N_PLURAL_TYPE_NUM];
    uint8_t (*locale_plural_fn)(int32_t num);
} lv_i18n_lang_t;

#define LV_I18N_ID_NOT_FOUND 0xFFFF

// 语言列表以 NULL 结束，首项为默认语言。
typedef const lv_i18n_lang_t * lv_i18n_language_pack_t;

extern const lv_i18n_language_pack_t lv_i18n_language_pack[];

#undef LV_I18N_OPTIMIZE
#define LV_I18N_IDX_s(str) (!strcmp(str, "56")?0: \
    LV_I18N_ID_NOT_FOUND)
#define LV_I18N_IDX_p(str) LV_I18N_ID_NOT_FOUND

const lv_font_t * lv_i18n_get_font_obj(const char * scheme_id, uint16_t font_size);

const char * lv_i18n_get_singular_by_idx(const char * msg_id, int msg_index);

const char * lv_i18n_get_plural_by_idx(const char * msg_id, int msg_index, int32_t num);

#ifdef LV_I18N_OPTIMIZE

#define _(text) lv_i18n_get_singular_by_idx(text, LV_I18N_IDX_s(text))
#define _p(text, num) lv_i18n_get_plural_by_idx(text, LV_I18N_IDX_p(text), num)

#else

int lv_i18n_get_singular_id(const char * phrase);

int lv_i18n_get_plural_id(const char * phrase);

#define _(text) lv_i18n_get_singular_by_idx(text, lv_i18n_get_singular_id(text))
#define _p(text, num) lv_i18n_get_plural_by_idx(text, lv_i18n_get_plural_id(text), num)

#endif

int lv_i18n_init(const lv_i18n_language_pack_t * langs);

int lv_i18n_init_default(void);

int lv_i18n_set_locale(const char * l_name);

const char * lv_i18n_get_current_locale(void);

void __lv_i18n_reset(void);

#ifdef __cplusplus
}
#endif

#endif
