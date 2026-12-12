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
#include <string.h>

/* BEKEN_USER_CODE_BEGIN includes */

/* BEKEN_USER_CODE_END includes */

#define MAX_DIGITAL_CLOCKS 32

typedef struct {
    lv_obj_t *label;
    int show_second;
    int use_ampm;
    int hour;
    int minute;
    int second;
} lv_digital_clock_inst_t;

static lv_timer_t *g_digital_clock_timer = NULL;
static lv_digital_clock_inst_t g_digital_clock_instances[MAX_DIGITAL_CLOCKS];
static int g_digital_clock_count = 0;

static void format_time_string(char *buf, int hour, int minute, int second, int use_ampm, int show_second)
{
    int display_hour = hour;
    const char *meridiem = "";

    if (use_ampm) {
        if (hour == 0) {
            display_hour = 12;
            meridiem = "AM";
        } else if (hour < 12) {
            display_hour = hour;
            meridiem = "AM";
        } else if (hour == 12) {
            display_hour = 12;
            meridiem = "PM";
        } else {
            display_hour = hour - 12;
            meridiem = "PM";
        }

        if (show_second) {
            lv_snprintf(buf, 32, "%02d:%02d:%02d %s", display_hour, minute, second, meridiem);
        } else {
            lv_snprintf(buf, 32, "%02d:%02d %s", display_hour, minute, meridiem);
        }
    } else {
        if (show_second) {
            lv_snprintf(buf, 32, "%02d:%02d:%02d", hour, minute, second);
        } else {
            lv_snprintf(buf, 32, "%02d:%02d", hour, minute);
        }
    }
}

void lv_digital_clock_timer(lv_timer_t *timer)
{
    int i;
    char time_str[32];

    i = 0;
    while (i < g_digital_clock_count) {
        lv_digital_clock_inst_t *inst = &g_digital_clock_instances[i];
        if (inst->label != NULL &&
            lv_obj_is_valid(inst->label) &&
            lv_obj_check_type(inst->label, &lv_label_class)) {

            inst->second++;
            if (inst->second >= 60) {
                inst->second = 0;
                inst->minute++;
            }
            if (inst->minute >= 60) {
                inst->minute = 0;
                inst->hour++;
            }
            if (inst->hour >= 24) {
                inst->hour = 0;
            }
            format_time_string(time_str, inst->hour, inst->minute, inst->second,
                             inst->use_ampm,
                             inst->show_second);
            lv_label_set_text(inst->label, time_str);
            i++;
        } else {
            int j;
            for (j = i; j < g_digital_clock_count - 1; j++) {
                g_digital_clock_instances[j] = g_digital_clock_instances[j + 1];
            }
            g_digital_clock_count--;
        }
    }
}

void lv_digital_clock_register(lv_obj_t *label, int show_second, int use_ampm, int hour, int minute, int second)
{
    char time_str[32];
    lv_digital_clock_inst_t *inst;

    if (g_digital_clock_count >= MAX_DIGITAL_CLOCKS) {
        return;
    }

    if (g_digital_clock_timer == NULL) {
        g_digital_clock_timer = lv_timer_create(lv_digital_clock_timer, 1000, NULL);
    }

    inst = &g_digital_clock_instances[g_digital_clock_count];
    inst->label = label;
    inst->show_second = show_second;
    inst->use_ampm = use_ampm;
    inst->hour = (hour >= 0 && hour < 24) ? hour : 0;
    inst->minute = (minute >= 0 && minute < 60) ? minute : 0;
    inst->second = (second >= 0 && second < 60) ? second : 0;
    g_digital_clock_count++;

    format_time_string(time_str, inst->hour, inst->minute, inst->second,
                       inst->use_ampm, inst->show_second);
    lv_label_set_text(label, time_str);
}

void lv_digital_clock_unregister(lv_obj_t *label)
{
    int i, j;
    for (i = 0; i < g_digital_clock_count; i++) {
        if (g_digital_clock_instances[i].label == label) {
            for (j = i; j < g_digital_clock_count - 1; j++) {
                g_digital_clock_instances[j] = g_digital_clock_instances[j + 1];
            }
            g_digital_clock_count--;
            break;
        }
    }
}

void bk_spinbox_block_text_input_cb(lv_event_t *e)
{
    lv_obj_t *obj = (lv_obj_t *)lv_event_get_target(e);
    if(obj == NULL) return;
    lv_textarea_set_insert_replace(obj, "");
}

/* BEKEN_USER_CODE_BEGIN file_tail */

/* BEKEN_USER_CODE_END file_tail */
