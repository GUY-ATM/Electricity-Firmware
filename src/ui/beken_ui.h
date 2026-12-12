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

#ifndef __BEKEN_UI_H__
#define __BEKEN_UI_H__

#ifdef __cplusplus
extern "C" {
#endif

#include "lvgl.h"
#include "bk_lvgl_compat.h"

/* BEKEN_USER_CODE_BEGIN includes */

/* BEKEN_USER_CODE_END includes */

#define SCREEN_WIDTH    172
#define SCREEN_HEIGHT   320

typedef struct
{

    lv_obj_t *page_1;
    lv_obj_t *page_1_background;
    lv_obj_t *page_1_ear2;
    lv_obj_t *page_1_between;
    lv_obj_t *page_1_black;
    lv_obj_t *page_1_ear;
    lv_obj_t *page_1_ke;
    lv_obj_t *page_1_earline;
} bk_lv_ui_t;

void init_page_page_1(bk_lv_ui_t *bk_ui);
void destroy_page_page_1(bk_lv_ui_t *bk_ui);

#ifndef BK_LVGL_TOOL_PC_SIMULATOR
#define BK_LVGL_TOOL_PC_SIMULATOR 0
#endif
#if BK_LVGL_TOOL_PC_SIMULATOR
#define BK_LVGL_TOOL_FS_PATH(sim_path, board_path) sim_path
#else
#define BK_LVGL_TOOL_FS_PATH(sim_path, board_path) board_path
#endif

void beken_ui_init(void);

int beken_get_screen_width(void);

int beken_get_screen_height(void);

extern bk_lv_ui_t bk_lv_tool_ui;

void lv_digital_clock_timer(lv_timer_t *timer);
void lv_digital_clock_register(lv_obj_t *label, int show_second, int use_ampm, int hour, int minute, int second);
void lv_digital_clock_unregister(lv_obj_t *label);
void lv_digital_clock_register(lv_obj_t *label, int show_second, int use_ampm, int hour, int minute, int second);
void lv_digital_clock_unregister(lv_obj_t *label);

void bk_spinbox_block_text_input_cb(lv_event_t *e);

#ifdef __cplusplus
}
#endif

#endif
