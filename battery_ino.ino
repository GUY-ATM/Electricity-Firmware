#include <Arduino.h>
#include "firmware_config.h"
#include "src/fw_log.h"

#include <lvgl.h>
#include "src/ui/beken_ui.h"
#include "src/ui/event_runtime.h"
#include "src/battery_data.h"
#include "src/ble_bridge.h"
#include "src/ui_theme.h"
#include "src/liquid_fit.h"
#include "src/vbat_monitor.h"
#include "src/media_store.h"
#include "src/wp_wifi.h"
#include "src/media_player.h"
#include "src/display_mode.h"
#include "src/media_relay.h"
#include "src/screen_button.h"
#include "src/backlight.h"
#include "src/ambient_light.h"

bool g_log_verbose = FW_LOG_VERBOSE;

#include <TFT_eSPI.h>
TFT_eSPI tft;

#define TFT_ROTATION 0

/* 屏幕尺寸须与 lv_conf.h 和 TFT_eSPI 的 User_Setup.h 一致。 */
#define SCREEN_W 172
#define SCREEN_H 320

#define DRAW_BUF_SIZE (SCREEN_W * 40)

static lv_color_t draw_buf[DRAW_BUF_SIZE];

/* 空电遮罩高度为 0 表示满电，为 LEVEL_MAX_H 表示空电。 */

#define LEVEL_MAX_H 304

static void battery_drive_level(int percent, bool animate) {
  if (bk_lv_tool_ui.page_1_black == NULL) {
    return;
  }
  if (percent < 0) percent = 0;
  if (percent > 100) percent = 100;

  int32_t target = ((100 - percent) * LEVEL_MAX_H) / 100;

  static int32_t last_target = LEVEL_MAX_H;
  if (target == last_target) {
    return;
  }
  last_target = target;

  lv_anim_delete(bk_lv_tool_ui.page_1_black, (lv_anim_exec_xcb_t)lv_obj_set_height);

  static bool s_first_drive = true;
  if (s_first_drive) {
    s_first_drive = false;
    lv_obj_set_height(bk_lv_tool_ui.page_1_black, LEVEL_MAX_H);
  }

  /* 壁纸模式不跑 LVGL 定时器，直接更新遮罩高度。 */

  if (!animate) {
    lv_obj_set_height(bk_lv_tool_ui.page_1_black, target);
    LOGV("[ui] 液面直接落位(非动画): %d%% -> 遮罩高 %d\n", percent, (int)target);
    return;
  }

  LOGV("[ui] 液面更新: %d%% -> 遮罩高 %d\n", percent, (int)target);

  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, bk_lv_tool_ui.page_1_black);
  lv_anim_set_exec_cb(&a, (lv_anim_exec_xcb_t)lv_obj_set_height);
  lv_anim_set_values(&a, lv_obj_get_height(bk_lv_tool_ui.page_1_black), target);
  lv_anim_set_duration(&a, LEVEL_ANIM_MS);
  lv_anim_set_path_cb(&a, lv_anim_path_linear);
  lv_anim_start(&a);
}

/* 亮屏前在黑屏窗口完成电池页重绘。 */

static void on_wake_prepare(void) {
  if (display_mode_owns_screen()) {
    return;
  }
  lv_obj_invalidate(lv_screen_active());
  lv_refr_now(NULL);
}

static void battery_on_data_forward(const battery_data_t *data) {
  if (data == NULL || !data->valid) {
    battery_drive_level(0, false);
    ble_bridge_notify_battery(NULL);
    return;
  }

  battery_drive_level(data->percent, !display_mode_owns_screen());

  ble_battery_t ble;
  ble.percent = (float)data->percent;
  ble.kwh = data->quantity;
  ble.days = data->days;

  ble_bridge_notify_battery(&ble);
}

static void ui_on_color(uint32_t rgb) {
  if (ble_bridge_is_sleeping()) {

    ui_theme_save_rgb(rgb);
    return;
  }

  ui_theme_set_rgb(rgb, UI_THEME_FADE_MS);
}

static void ui_on_cal(int16_t *cal) {
  ui_theme_cal_t c;
  c.sat = cal[0];
  c.light = cal[1];
  c.gamma = cal[2];
  c.gain_r = cal[3];
  c.gain_g = cal[4];
  c.gain_b = cal[5];

  if (ble_bridge_is_sleeping()) {

    ui_theme_save_cal(&c);
  } else {
    ui_theme_set_cal(&c);
    ui_theme_get_cal(&c);
  }

  cal[0] = c.sat;
  cal[1] = c.light;
  cal[2] = c.gamma;
  cal[3] = c.gain_r;
  cal[4] = c.gain_g;
  cal[5] = c.gain_b;
}

static bool ble_on_command(const char *action, const char *value) {
  if (strcmp(action, "poll_interval") == 0 && value != NULL && value[0] != '\0') {

    battery_data_set_poll_interval((uint32_t)strtoul(value, NULL, 10));
    return true;
  }

  return true;
}

static uint32_t my_tick_get_cb(void) {
  return millis();
}

static void my_disp_flush(lv_display_t *disp_drv, const lv_area_t *area, uint8_t *px_map) {
  /* 壁纸独占屏幕时丢弃 LVGL 像素。 */

  if (display_mode_owns_screen()) {
    lv_disp_flush_ready(disp_drv);
    return;
  }

  uint32_t w = lv_area_get_width(area);
  uint32_t h = lv_area_get_height(area);

  tft.startWrite();
  tft.setAddrWindow(area->x1, area->y1, w, h);
  tft.pushPixels((uint16_t *)px_map, w * h);
  tft.endWrite();

  lv_disp_flush_ready(disp_drv);
}

/* 在 setup() 前拉低背光，避免上电闪现旧画面。 */

void initVariant() {
  backlight_gpio_off_raw();
}

void setup() {
  backlight_gpio_off_raw();

  Serial.begin(FW_SERIAL_BAUD);
  LOGI("battery_ino start (ESP32-S3, BL=GPIO%d)\n", BL_PIN);

  LOGI("========== 固件版本: %s (ed=%s, 数据源=%s) ==========\n",
       FW_EDITION_NAME, FW_EDITION_TAG, FW_EDITION_SOURCE);

  screen_button_init();

  vbat_init();

  /* 在初始化 LVGL 前申请氛围灯 RMT 通道。 */

  ambient_light_begin();

  lv_init();
  lv_tick_set_cb(my_tick_get_cb);

  tft.init();
  /* 在 tft.init() 后交给 LEDC；TFT_eSPI 不得定义 TFT_BL。 */

  backlight_init();

  backlight_set_wake_prepare_cb(on_wake_prepare);
  backlight_set(0);
  tft.setRotation(TFT_ROTATION);
  /* 交换 RGB565 字节序后再推屏。 */

  tft.setSwapBytes(true);
  tft.fillScreen(TFT_BLACK);

  lv_display_t *disp = lv_display_create(SCREEN_W, SCREEN_H);
  lv_display_set_color_format(disp, LV_COLOR_FORMAT_RGB565);
  lv_display_set_flush_cb(disp, my_disp_flush);
  lv_display_set_buffers(disp, draw_buf, NULL, sizeof(draw_buf), LV_DISPLAY_RENDER_MODE_PARTIAL);

  beken_ui_init();

#if BATT_DESIGNER_INTRO

#else

  lv_anim_delete(bk_lv_tool_ui.page_1_black, NULL);

  lv_obj_set_height(bk_lv_tool_ui.page_1_black, LEVEL_MAX_H);
#endif

  ui_theme_init(bk_lv_tool_ui.page_1_ear2, bk_lv_tool_ui.page_1_between);

  liquid_fit_init(bk_lv_tool_ui.page_1_between, bk_lv_tool_ui.page_1_black);

  LOGI("UI loaded, screen %dx%d\n",
       beken_get_screen_width(), beken_get_screen_height());

  /* 先校验壁纸存储，再恢复显示模式。 */

  media_store_init();
  display_mode_init();

  /* 先渲染首帧，再点亮背光。 */

  lv_refr_now(disp);

  display_mode_apply_initial();

  backlight_set_now(FW_SCREEN_BRIGHTNESS);

  /* 在启动 WiFi 前预留媒体缓冲。 */

  media_relay_reserve();

  battery_data_init(battery_on_data_forward);

  LOGILN("battery_data module started");

  ble_bridge_init(ble_on_command);

  ble_bridge_set_activity_cb(battery_data_note_activity);

  ble_bridge_set_brightness_cb(backlight_set);

  ble_bridge_set_color_cb(ui_on_color);

  ble_bridge_set_color_cache(ui_theme_get_rgb());

  {
    ui_theme_cal_t c;
    ui_theme_get_cal(&c);
    int16_t cal[BLE_CAL_ITEMS] = { c.sat, c.light, c.gamma, c.gain_r, c.gain_g, c.gain_b };
    ble_bridge_set_cal_cache(cal);
    ble_bridge_set_cal_cb(ui_on_cal);
  }

  backlight_set_now(ble_bridge_get_brightness());

  /* 在电量模块初始化后、首次 loop 前同步轮询间隔。 */

  battery_data_set_poll_interval(ble_bridge_get_poll_interval());

  LOGILN("ble_bridge module started");
}

void loop() {

  media_store_tick();
  wp_wifi_tick();

  /* 两枚按键都须每轮轮询，推进消抖。 */

  if (screen_button_wall_pressed()) {
    if (display_mode_on_media()) {
      media_relay_send_cmd(MEDIA_OP_NEXT);
    } else {
      display_mode_toggle_wall();
    }
  }
  if (screen_button_power_pressed()) {
    backlight_toggle();
  }

  /* 每轮推进背光渐变。 */

  backlight_tick();

  /* 在 display_mode_tick() 前执行媒体中继，每轮仅一次。 */

  media_relay_tick();

  display_mode_tick(battery_data_is_sleeping());

  /* 在显示更新、封面取色后更新氛围灯。 */

  ambient_light_tick(display_mode_on_media());

  /* 自动进媒体页须有已就绪封面；用户手选壁纸时不抢占。 */

  {
    static uint32_t s_cover_seen = 0;
    static uint32_t s_cover_tried = 0;
    static bool s_phone_was_alive = false;
    static bool s_was_no_content = false;
    static uint32_t s_retry_at = 0;
    static uint8_t s_retry_left = 0;

    static uint32_t s_session = 0;
    static bool s_was_playing = false;
    const uint32_t session = media_relay_session_id();
    const bool alive = media_relay_phone_alive(12000);
    const uint32_t cc = media_relay_cover_crc();
    const bool no_content = media_relay_no_content();
    int st = 0;
    const bool playing = media_relay_playback(&st, NULL, NULL, NULL) && st == 1;
    const bool exiting = display_mode_on_media() && display_mode_get() != DISP_MEDIA;
    const bool blocked = media_store_upload_active() || exiting;
    if (session != s_session || !alive || blocked) {
      s_session = session;
      s_cover_seen = s_cover_tried = 0;
      s_phone_was_alive = s_was_playing = false;
      s_retry_left = 0;
    }

    // 上传或退场期间不消耗触发机会；封面和状态帧允许任意先后到达。
    const bool ready = !blocked && alive && !no_content && cc != 0;
    const bool fresh_cover = cc != s_cover_seen && cc != s_cover_tried;
    const bool playback_started = playing && !s_was_playing;
    const bool trigger = ready && (fresh_cover || !s_phone_was_alive ||
                                    s_was_no_content || playback_started);
    s_phone_was_alive = alive && !blocked;
    s_was_no_content = no_content;
    s_was_playing = playing && ready;

    bool want = false;
    if (trigger) {
      LOGI("[disp] 自动切页判定 session=%lu page=%s pin=%d st=%d crc=%08lX\n",
           (unsigned long)session, display_mode_tag(), (int)display_mode_wall_pinned(),
           st, (unsigned long)cc);
      want = true;
      s_retry_left = 10;
      s_retry_at = millis();
      s_cover_tried = cc;
    } else if (s_retry_left > 0 && ready && (uint32_t)(millis() - s_retry_at) >= 1000) {
      want = true;
      s_retry_at = millis();
      s_retry_left--;
    }

    if (want) {
      if (display_mode_auto_media()) {

        s_cover_seen = cc;
        s_retry_left = 0;
      } else if (display_mode_on_media() || display_mode_wall_pinned()) {

        s_cover_seen = cc;
        s_retry_left = 0;
      }
    }
  }

  /* 仅在电池界面运行 LVGL 定时器。 */
  if (!display_mode_owns_screen()) {
    lv_timer_handler();
  }

  // Keep station reconnect/sleep from shutting down the temporary AP.
  if (!wp_wifi_active()) battery_data_tick();

  /* 向 BLE 层同步休眠状态；休眠时设置只写 NVS。 */

  ble_bridge_set_sleeping(battery_data_is_sleeping());

  ble_bridge_tick();

  vbat_tick();

  delay(wp_wifi_active() ? 1 : (display_mode_on_media() ? 2 : (display_mode_owns_screen() && !backlight_is_off() ? 1 : 5)));
}
