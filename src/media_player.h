#ifndef __MEDIA_PLAYER_H__
#define __MEDIA_PLAYER_H__

#include <Arduino.h>
#include <stdint.h>
#include <stdbool.h>

bool media_player_load(void);

bool media_player_active(void);

/* 首帧解码失败返回 false，调用方须退回电池界面。 */

bool media_player_start(void);

void media_player_stop(void);

/* 在主循环推进播放。 */

void media_player_tick(bool paused);

uint32_t media_player_last_frame_ms(void);

#endif
