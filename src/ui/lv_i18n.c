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

#include "./lv_i18n.h"

/* BEKEN_USER_CODE_BEGIN includes */

/* BEKEN_USER_CODE_END includes */

static const lv_i18n_language_pack_t * current_lang_pack;
static const lv_i18n_lang_t * current_lang;

#define UNUSED(x) (void)(x)

static inline uint32_t op_n(int32_t val) { return (uint32_t)(val < 0 ? -val : val); }

static inline uint32_t op_i(uint32_t val) { return val; }

static inline uint32_t op_v(uint32_t val) { UNUSED(val); return 0; }

static inline uint32_t op_w(uint32_t val) { UNUSED(val); return 0; }

static inline uint32_t op_f(uint32_t val) { UNUSED(val); return 0; }

static inline uint32_t op_t(uint32_t val) { UNUSED(val); return 0; }

static inline uint32_t op_e(uint32_t val) { UNUSED(val); return 0; }

const lv_i18n_language_pack_t lv_i18n_language_pack[] = {
    NULL
};

#ifndef LV_I18N_OPTIMIZE

static const char * singular_idx[] = {
    "56",
};

static const char * plural_idx[] = {
    NULL,
};

#endif

static const char * i18n_font_scheme_default[] = {
    NULL
};

static const char * i18n_font_locale_order[] = {
    NULL
};

typedef struct {
    const char * scheme_id;
    const char * * mapping;
} i18n_font_scheme_entry_t;

static const i18n_font_scheme_entry_t i18n_font_schemes[] = {
    { "default", i18n_font_scheme_default },
    { NULL, NULL }
};

const char * lv_i18n_get_singular_by_idx(const char *msg_id, int msg_index)
{
    if(current_lang == NULL || msg_index == LV_I18N_ID_NOT_FOUND) return msg_id;

    const lv_i18n_lang_t * lang = current_lang;
    const char * txt;

    if(lang->singulars != NULL) {
        txt = lang->singulars[msg_index];
        if (txt != NULL) return txt;
    }

    if(lang == current_lang_pack[0]) return msg_id;
    lang = current_lang_pack[0];

    if(lang->singulars != NULL) {
        txt = lang->singulars[msg_index];
        if (txt != NULL) return txt;
    }

    return msg_id;
}

const char * lv_i18n_get_plural_by_idx(const char * msg_id, int msg_index, int32_t num)
{
    if(current_lang == NULL || msg_index == LV_I18N_ID_NOT_FOUND) return msg_id;

    const lv_i18n_lang_t * lang = current_lang;
    const char * txt;
    lv_i18n_plural_type_t ptype;

    if(lang->locale_plural_fn != NULL) {
        ptype = lang->locale_plural_fn(num);

        if(lang->plurals[ptype] != NULL) {
            txt = lang->plurals[ptype][msg_index];
            if (txt != NULL) return txt;
        }
    }

    if(lang == current_lang_pack[0]) return msg_id;
    lang = current_lang_pack[0];

    if(lang->locale_plural_fn != NULL) {
        ptype = lang->locale_plural_fn(num);

        if(lang->plurals[ptype] != NULL) {
            txt = lang->plurals[ptype][msg_index];
            if (txt != NULL) return txt;
        }
    }

    return msg_id;
}

#ifdef LV_I18N_OPTIMIZE

#else

static int __lv_i18n_get_id(const char * phrase, const char * * list, int len)
{
    uint16_t i;
    for(i = 0; i < len; i++) {
        if(strcmp(list[i], phrase) == 0) return i;
    }
    return LV_I18N_ID_NOT_FOUND;
}

int lv_i18n_get_singular_id(const char * phrase)
{
    return __lv_i18n_get_id(phrase, singular_idx, sizeof(singular_idx) / sizeof(singular_idx[0]));
}

int lv_i18n_get_plural_id(const char * phrase)
{
    return __lv_i18n_get_id(phrase, plural_idx, sizeof(plural_idx) / sizeof(plural_idx[0]));
}

#endif

void __lv_i18n_reset(void)
{
    current_lang_pack = NULL;
    current_lang = NULL;
}

int lv_i18n_init(const lv_i18n_language_pack_t * langs)
{
    if(langs == NULL) return -1;
    if(langs[0] == NULL) return -1;

    current_lang_pack = langs;
    current_lang = langs[0];

    /* BEKEN_USER_CODE_BEGIN init_hook */

/* BEKEN_USER_CODE_END init_hook */
    return 0;
}

int lv_i18n_init_default(void)
{
    return lv_i18n_init(lv_i18n_language_pack);
}

int lv_i18n_set_locale(const char * l_name)
{
    if(current_lang_pack == NULL) return -1;

    uint16_t i;

    for(i = 0; current_lang_pack[i] != NULL; i++) {

        if(strcmp(current_lang_pack[i]->locale_name, l_name) == 0) {
            current_lang = current_lang_pack[i];

            /* BEKEN_USER_CODE_BEGIN set_locale_hook */

/* BEKEN_USER_CODE_END set_locale_hook */
            return 0;
        }
    }

    return -1;
}

const char * lv_i18n_get_current_locale(void)
{
    if(!current_lang) return NULL;
    return current_lang->locale_name;
}

/* BEKEN_USER_CODE_BEGIN file_tail */

/* BEKEN_USER_CODE_END file_tail */
