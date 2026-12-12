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

#include "lvgl.h"
#include "beken_ui.h"
#include "bk_lvgl_compat.h"
#include <stdio.h>
#include "lv_i18n.h"

/* BEKEN_USER_CODE_BEGIN includes */

/* BEKEN_USER_CODE_END includes */

bk_lv_ui_t bk_lv_tool_ui = {0};

int beken_get_screen_width(void)
{
    return SCREEN_WIDTH;
}

int beken_get_screen_height(void)
{
    return SCREEN_HEIGHT;
}

void beken_ui_init(void)
{

    lv_i18n_init_default();

    lv_i18n_set_locale("zh_CN");

    init_page_page_1(&bk_lv_tool_ui);
    lv_screen_load(bk_lv_tool_ui.page_1);

    /* BEKEN_USER_CODE_BEGIN implementation */

/* BEKEN_USER_CODE_END implementation */
}

/* BEKEN_USER_CODE_BEGIN file_tail */

/* BEKEN_USER_CODE_END file_tail */
