#ifndef __MEDIA_VIEW_H__
#define __MEDIA_VIEW_H__

#include <Arduino.h>
#include "../firmware_config.h"
#include <stdint.h>
#include <stdbool.h>

#define MV_W                320
#define MV_H                172

#define MV_ROTATION         3

/* 竖屏方向须与 TFT_ROTATION 一致。 */

#define MV_ROTATION_BASE    0

#define MV_CANVAS_X         2
#define MV_CANVAS_Y         4
#define MV_CANVAS_S         148

#define MV_COVER_CX         (MV_CANVAS_X + MV_CANVAS_S / 2)
#define MV_COVER_CY         (MV_CANVAS_Y + MV_CANVAS_S / 2)
#define MV_DISC_R           70

#define MV_BOX              (MV_DISC_R * 2)
#define MV_COVER_LEFT       (MV_COVER_CX - MV_BOX / 2)
#define MV_COVER_TOP        (MV_COVER_CY - MV_BOX / 2)

#define MV_TEXT_X           156
#define MV_TEXT_Y           8
#define MV_TEXT_MAX_W       156
#define MV_TEXT_MAX_H       132

#define MV_BAR_X            (MV_COVER_CX - MV_DISC_R)
#define MV_BAR_Y            156
#define MV_BAR_W            (MV_TEXT_X + MV_TEXT_MAX_W - MV_BAR_X)

#define MV_BAR_H            7

#define MV_BG               0x0000
#define MV_DISC_EMPTY       0x39E7

#define MV_BAR_TRACK        0x3186
#define MV_BAR_FILL         0xFFFF

#define MV_ENT_ARM_MS       280
#define MV_ENT_SLIDE_MS     400
#define MV_ENT_BAR_DELAY_MS 120
#define MV_ENT_BAR_MS       200

#define MV_ENT_SLIDE_T0     (MV_ENT_ARM_MS)
#define MV_ENT_SLIDE_T1     (MV_ENT_SLIDE_T0 + MV_ENT_SLIDE_MS)
#define MV_ENT_BAR_T0       (MV_ENT_SLIDE_T1 + MV_ENT_BAR_DELAY_MS)
#define MV_ENT_END_MS       (MV_ENT_BAR_T0 + MV_ENT_BAR_MS)

#define MV_ENT_SLIDE_FROM   (-(MV_CANVAS_S + 20))

#define MV_ENT_TEXT_MS      340
#define MV_ENT_TEXT_T0      MV_ENT_SLIDE_T0
#define MV_ENT_TEXT_T1      (MV_ENT_TEXT_T0 + MV_ENT_TEXT_MS)

#define MV_ENT_TEXT_FROM    (MV_W - MV_TEXT_X)

#define MV_SWAP_SLIDE_MS    360
#define MV_SWAP_HOLD_MS     220
#define MV_SWAP_TOTAL_MS    (MV_SWAP_SLIDE_MS + MV_SWAP_HOLD_MS)
#define MV_SWAP_SLIDE_FROM  MV_ENT_SLIDE_FROM

#define MV_EXIT_BAR_MS      200
#define MV_EXIT_GAP_MS      50
#define MV_EXIT_SLIDE_MS    320
#define MV_EXIT_ARM_MS      200
#define MV_EXIT_BLACK_MS    120

#define MV_EXIT_SLIDE_T0    (MV_EXIT_BAR_MS + MV_EXIT_GAP_MS)
#define MV_EXIT_ARM_T0      (MV_EXIT_SLIDE_T0 + MV_EXIT_SLIDE_MS)
#define MV_EXIT_END_MS      (MV_EXIT_ARM_T0 + MV_EXIT_ARM_MS)
#define MV_EXIT_DONE_MS     (MV_EXIT_END_MS + MV_EXIT_BLACK_MS)

bool media_view_available(void);

/* 仅在主循环切入媒体页。 */

bool media_view_enter(void);

/* 返回 true 时等待退场动画，不要立即退出。 */

bool media_view_exit_begin(void);

bool media_view_exit_finished(void);

void media_view_exit(void);

void media_view_restore_rotation(void);

/* 仅在媒体页可见时从主循环调用。 */

void media_view_tick(bool paused);

void media_view_invalidate_cover(void);

void media_view_invalidate_text(void);

float media_view_angle(void);

#endif
