#include "display_mode.h"
#include "fw_log.h"
#include "backlight.h"
#include "media_player.h"
#include "media_relay.h"
#include "media_store.h"
#include "media_view.h"

#include <lvgl.h>
#include <Preferences.h>

#define DISP_NS    "disp"
#define DISP_KEY   "mode"

static Preferences s_prefs;
static bool        s_prefs_ok = false;

static disp_mode_t s_mode = DISP_BATT;

/* BLE 回调提交切换请求，由主循环处理。 */
static volatile bool s_req_pending = false;
static volatile disp_mode_t s_req = DISP_BATT;

static bool        s_ext_active = false;
static disp_mode_t s_shown_mode   = DISP_BATT;

static bool s_uploading = false;

static bool     s_media_resume      = false;
static uint32_t s_media_resume_hold = 0;

#define DISP_MEDIA_RESUME_HOLD_MS  5000u

#define DISP_MEDIA_IDLE_MS  12000UL
static bool s_wall_pinned = false;
static uint32_t s_wall_pin_session = 0;

// 只阻止当前活跃会话抢回壁纸，未开中继时按键不锁下一次中继。
static void pin_wall_for_current_session(void)
{
    s_wall_pin_session = media_relay_session_id();
    s_wall_pinned = media_relay_phone_alive(DISP_MEDIA_IDLE_MS) && !media_relay_no_content();
    LOGI("[disp] 按键选择壁纸: session=%lu pin=%d\n",
         (unsigned long)s_wall_pin_session, (int)s_wall_pinned);
}

#define DISP_MEDIA_GONE_MS  4000UL
static uint32_t s_media_gone_since = 0;

static bool s_media_exit_empty = false;

#define DISP_WALL_PLAY_MS  (10UL * 60UL * 1000UL)
static uint32_t s_active_until_ms = 0;

static void mark_active(void)
{
    s_active_until_ms = millis() + DISP_WALL_PLAY_MS;
}

static void mode_name(disp_mode_t m, char *buf, size_t len)
{
    const char *s = (m == DISP_WALL_STATIC) ? "静态壁纸"
                  : (m == DISP_WALL_ANIM)   ? "动态壁纸"
                  : (m == DISP_MEDIA)       ? "媒体页"
                                            : "电池界面";
    snprintf(buf, len, "%s", s);
}

static bool mode_fits_clip(disp_mode_t m)
{

    if (m == DISP_MEDIA) return media_view_available();

    const media_clip_t *c = media_store_clip();
    if (c == NULL || !c->valid) return false;
    if (m == DISP_WALL_STATIC) return c->kind == MEDIA_KIND_STATIC;
    if (m == DISP_WALL_ANIM)   return c->kind == MEDIA_KIND_ANIM;
    return true;
}

static void save_mode(disp_mode_t m)
{
    if (!s_prefs_ok) return;
    if (s_prefs.getUChar(DISP_KEY, 0xFF) == (uint8_t)m) return;
    s_prefs.putUChar(DISP_KEY, (uint8_t)m);
}

static bool s_exit_anim = false;

static void show_batt(bool redraw)
{

    if (s_shown_mode != DISP_BATT || s_ext_active) backlight_wake();

    media_player_stop();

    /* 先恢复屏幕方向，再重绘 LVGL。 */

    if (s_shown_mode == DISP_MEDIA) {

        if (media_view_exit_begin()) {
            s_exit_anim = true;
            return;
        }
        s_exit_anim = false;
        media_view_exit();
        media_view_restore_rotation();
        redraw = true;
    }

    s_ext_active = false;
    s_shown_mode = DISP_BATT;
    if (redraw) {

        lv_obj_invalidate(lv_screen_active());
        lv_refr_now(NULL);
    }
}

static bool show_media(char *msg, size_t msg_len)
{
    if (!media_view_available()) {
        if (msg && msg_len) snprintf(msg, msg_len, "no media");
        return false;
    }

    backlight_wake();

    /* 先停壁纸播放器，避免两个绘制路径同时占用 SPI。 */

    media_player_stop();

    if (!media_view_enter()) {
        if (msg && msg_len) snprintf(msg, msg_len, "view failed");

        media_view_restore_rotation();
        return false;
    }

    s_ext_active = true;
    s_shown_mode = DISP_MEDIA;

    s_exit_anim = false;

    mark_active();
    return true;
}

static bool show_wall(disp_mode_t m, char *msg, size_t msg_len)
{
    if (!mode_fits_clip(m)) {
        if (msg && msg_len) {
            const media_clip_t *c = media_store_clip();
            if (c == NULL || !c->valid) {
                snprintf(msg, msg_len, "no wallpaper");
            } else {
                snprintf(msg, msg_len, "clip is %s",
                         c->kind == MEDIA_KIND_ANIM ? "animated" : "static");
            }
        }
        return false;
    }

    backlight_wake();

    if (s_shown_mode == DISP_MEDIA) {
        media_view_exit();
        media_view_restore_rotation();

        s_exit_anim = false;
    }

    if (!media_player_load()) {
        if (msg && msg_len) snprintf(msg, msg_len, "load failed");
        return false;
    }
    /* 首帧解码失败须回到电池页。 */

    if (!media_player_start()) {
        if (msg && msg_len) snprintf(msg, msg_len, "decode failed");
        return false;
    }

    s_ext_active = true;
    s_shown_mode   = m;
    mark_active();
    return true;
}

static void sync_screen(void)
{
    /* Flash 擦写期间退到电池页，停止壁纸绘制。 */
    const bool blocked = s_uploading;

    const bool want_media = (s_mode == DISP_MEDIA) && !blocked && media_view_available();
    const bool want_wall  = (s_mode == DISP_WALL_STATIC || s_mode == DISP_WALL_ANIM) &&
                            !blocked && mode_fits_clip(s_mode);

    if (want_media) {
        if (s_shown_mode == DISP_MEDIA) return;
        char msg[32] = {0};
        if (!show_media(msg, sizeof(msg))) {
            LOGE("[disp] 切到媒体页失败(%s)，退回电池界面\n", msg);
            show_batt(s_ext_active);
        }
        return;
    }

    if (want_wall) {
        if (s_ext_active && s_shown_mode == s_mode) return;
        char msg[32] = {0};
        if (!show_wall(s_mode, msg, sizeof(msg))) {
            char nb[16];
            mode_name(s_mode, nb, sizeof(nb));
            LOGE("[disp] 切到%s失败(%s)，退回电池界面\n", nb, msg);
            show_batt(s_ext_active);
        }
        return;
    }

    if (s_ext_active) {
        char nb[16];
        mode_name(s_mode, nb, sizeof(nb));
        LOGV("[disp] 退回电池界面（%s）\n",
             s_uploading ? "上传中" : "无可用内容");
        show_batt(true);
    }
}

void display_mode_init(void)
{
    s_prefs_ok = s_prefs.begin(DISP_NS, false);

    uint8_t saved = s_prefs_ok ? s_prefs.getUChar(DISP_KEY, (uint8_t)DISP_BATT)
                               : (uint8_t)DISP_BATT;

    s_mode = (disp_mode_t)saved;
    if (s_mode != DISP_BATT && !mode_fits_clip(s_mode)) {

        char nb[16];
        mode_name(s_mode, nb, sizeof(nb));
        LOGV("[disp] 上次是%s，但 Flash 里没有匹配的数据，本次先用电池界面\n", nb);
        s_mode = DISP_BATT;
    }

    s_req_pending  = false;
    s_ext_active = false;
    s_shown_mode   = DISP_BATT;
    s_uploading    = false;
    s_media_gone_since = 0;
    s_exit_anim    = false;
    s_media_resume = false;
    s_media_resume_hold = 0;
    s_wall_pinned = false;
    media_store_set_erase_paused(false);

    char nb[16];
    mode_name(s_mode, nb, sizeof(nb));
    LOGI("[disp] 屏幕内容模式: %s\n", nb);
}

void display_mode_apply_initial(void)
{

    sync_screen();
}

disp_mode_t display_mode_get(void) { return s_mode; }

bool display_mode_request(disp_mode_t m)
{
    s_req = m;
    s_req_pending = true;
    return true;
}

bool display_mode_toggle_wall(void)
{

    if (s_shown_mode == DISP_MEDIA) {

        LOGVLN("[disp] 媒体页不响应壁纸键（GPIO1 此时是下一曲，见按键分发）");
        return false;
    }

    if (s_ext_active && s_shown_mode != DISP_MEDIA) {

        s_wall_pinned = false;
        return display_mode_request(DISP_BATT);
    }

    if (!s_ext_active &&
        (s_mode == DISP_WALL_STATIC || s_mode == DISP_WALL_ANIM)) {

        LOGVLN("[disp] 壁纸键：屏幕被临时占用，重试切回原内容");
        pin_wall_for_current_session();
        return display_mode_request(s_mode);
    }

    const media_clip_t *c = media_store_clip();
    if (c == NULL || !c->valid) {
        LOGVLN("[disp] 壁纸键：Flash 里没有有效壁纸，保持当前画面");
        return false;
    }

    pin_wall_for_current_session();
    return display_mode_request((c->kind == MEDIA_KIND_ANIM) ? DISP_WALL_ANIM
                                                             : DISP_WALL_STATIC);
}

bool display_mode_auto_media(void)
{

    if (s_shown_mode == DISP_MEDIA || display_mode_wall_pinned()) return false;

    if (s_uploading) return false;

    if (!media_view_available()) return false;

    if (media_relay_cover_crc() == 0) {
        LOGVLN("[disp] 自动进媒体页被拒：封面还没就绪");
        return false;
    }

    if (!media_relay_phone_alive(DISP_MEDIA_IDLE_MS)) return false;

    const disp_mode_t prev = s_mode;
    s_mode = DISP_MEDIA;
    sync_screen();

    if (!s_ext_active) {

        s_mode = prev;
        LOGELN("[disp] 封面就绪但切换失败，保持原来的画面");
        return false;
    }

    s_wall_pinned = false;

    LOGV("[disp] 封面就绪（CRC %08X），自动进入媒体页\n",
         (unsigned)media_relay_cover_crc());
    return true;
}

bool display_mode_set_now(disp_mode_t m, char *msg, size_t msg_len)
{

    if (s_media_resume_hold != 0) {
        const bool in_window = (int32_t)(s_media_resume_hold - millis()) > 0;
        if (!in_window || s_shown_mode != DISP_MEDIA) {
            s_media_resume_hold = 0;
        } else if (m == DISP_WALL_STATIC || m == DISP_WALL_ANIM) {
            s_media_resume_hold = 0;
            LOGVLN("[disp] 已回到媒体页，忽略 App 上传后的自动壁纸切换");
            if (msg && msg_len) snprintf(msg, msg_len, "media playing");
            return false;
        }
    }

    if (m != DISP_BATT && !mode_fits_clip(m)) {
        if (msg && msg_len) {
            const media_clip_t *c = media_store_clip();
            snprintf(msg, msg_len, "%s",
                     (c == NULL || !c->valid) ? "no wallpaper"
                                              : "kind mismatch");
        }
        return false;
    }

    disp_mode_t old = s_mode;

    if (m == DISP_BATT || m == DISP_MEDIA) s_wall_pinned = false;
    s_mode = m;
    sync_screen();

    if (m != DISP_BATT && !s_ext_active) {
        s_mode = old;
        if (msg && msg_len) {

            snprintf(msg, msg_len, "%s",
                     s_uploading ? "uploading"
                   : (m == DISP_MEDIA && !media_view_available()) ? "no media"
                                  : "switch failed");
        }
        return false;
    }

    save_mode(s_mode);
    if (msg && msg_len) {
        char nb[16];
        mode_name(s_mode, nb, sizeof(nb));
        snprintf(msg, msg_len, "%s", nb);
    }
    return true;
}

void display_mode_tick(bool app_sleeping)
{
    // 即使停中继时已经在壁纸页，也要释放当前会话的按键锁。
    if (s_wall_pinned && !display_mode_wall_pinned()) {
        s_wall_pinned = false;
        LOGILN("[disp] 中继会话结束，解除壁纸锁定");
    }
    /* 退场动画结束前暂停 Flash 擦除。 */

    media_store_set_erase_paused(s_exit_anim && s_shown_mode == DISP_MEDIA);

    bool up = media_store_upload_active();
    if (up != s_uploading) {
        s_uploading = up;
        if (up) {

            // 旧壁纸的按键锁定不应继承到新上传的壁纸。
            s_wall_pinned = false;
            s_media_resume_hold = 0;
            s_media_resume = (s_shown_mode == DISP_MEDIA && !s_exit_anim);
            if (s_media_resume) {
                LOGVLN("[disp] 开始接收壁纸数据：媒体页先播退场动画，再回电池界面");
            } else {
                LOGVLN("[disp] 开始接收壁纸数据，屏幕暂时回到电池界面");
            }
        } else {
            LOGVLN("[disp] 接收结束，恢复用户选择的模式");

            // 包括上传期间才开始播放的情况，保护随后自动进入的媒体页。
            s_media_resume_hold = millis() + DISP_MEDIA_RESUME_HOLD_MS;
            if (s_media_resume &&
                media_view_available() &&
                media_relay_cover_crc() != 0 &&
                media_relay_any_link() &&
                media_relay_phone_alive(DISP_MEDIA_IDLE_MS) &&
                !media_relay_no_content()) {
                s_mode = DISP_MEDIA;
                LOGVLN("[disp] 上传结束：音乐还在放，回媒体页（重放入场动画）");
            } else if (s_media_resume) {

                s_mode = DISP_BATT;
                LOGVLN("[disp] 上传结束：音乐已停，不再回媒体页");
            }
            s_media_resume = false;
        }
        sync_screen();
    }

    if (s_req_pending) {
        s_req_pending = false;
        disp_mode_t m = s_req;
        char msg[32] = {0};
        char nb_old[16], nb_new[16];
        mode_name(s_mode, nb_old, sizeof(nb_old));
        mode_name(m, nb_new, sizeof(nb_new));
        if (display_mode_set_now(m, msg, sizeof(msg))) {
            LOGI("[disp] 切换请求: %s -> %s\n", nb_old, nb_new);
        } else {
            LOGE("[disp] 切换请求未生效: %s -> %s (%s)\n",
                 nb_old, nb_new, msg);
        }
    }

    if (s_shown_mode == DISP_MEDIA && !s_exit_anim) {

        if (media_relay_take_relay_off()) {
            s_media_gone_since = 0;
            LOGVLN("[disp] App 主动停止中继，立即退回电池界面");
            s_mode = DISP_BATT;
            s_wall_pinned = false;
            show_batt(true);
            return;
        }

        const bool alive = media_relay_any_link() && media_relay_phone_alive(DISP_MEDIA_IDLE_MS);

        const bool empty = media_relay_no_content();

        if (alive && !empty) {
            if (s_media_gone_since != 0) {
                LOGVLN("[disp] 恢复播放 / 中继恢复，继续留在媒体页");
                s_media_gone_since = 0;
            }
        } else {
            if (s_media_gone_since == 0) {
                s_media_gone_since = millis();
                s_media_exit_empty = empty;
                LOGVLN(empty
                       ? "[disp] App 报告没有正在播放的内容，4 秒后退出媒体页"
                       : "[disp] 手机中继已静默，4 秒后确认是否退出媒体页");
            } else if ((uint32_t)(millis() - s_media_gone_since) >= DISP_MEDIA_GONE_MS) {
                s_media_gone_since = 0;
                LOGVLN(s_media_exit_empty
                       ? "[disp] 没有正在播放的内容，退回电池界面"
                       : "[disp] 手机中继已断开，退回电池界面");

                s_mode = DISP_BATT;
                s_wall_pinned = false;
                show_batt(true);
            }
        }
    } else {
        s_media_gone_since = 0;

        media_relay_take_relay_off();
    }

    bool idle_expired = (int32_t)(millis() - s_active_until_ms) > 0;

    const bool frozen = (app_sleeping && idle_expired) || s_uploading || backlight_is_off();

    if (s_shown_mode == DISP_MEDIA) {

        media_view_tick(s_uploading || backlight_is_off());

        if (media_view_exit_finished()) {
            LOGVLN("[disp] 媒体页退场动画结束，切回电池界面");
            s_exit_anim = false;
            show_batt(true);
        }
    } else {
        media_player_tick(frozen);
        if (!frozen && s_ext_active && s_shown_mode != DISP_MEDIA && !media_player_active()) {
            s_mode = DISP_BATT;
            s_wall_pinned = false;
            show_batt(true);
        }
    }
}

bool display_mode_on_media(void)
{
    return s_shown_mode == DISP_MEDIA;
}

bool display_mode_owns_screen(void)
{
    return s_ext_active;
}

bool display_mode_wall_pinned(void)
{
    return s_wall_pinned && s_wall_pin_session == media_relay_session_id() &&
           media_relay_phone_alive(DISP_MEDIA_IDLE_MS) && !media_relay_no_content();
}

const char *display_mode_tag(void)
{
    if (!s_ext_active) return "b";
    if (s_shown_mode == DISP_MEDIA) return "m";
    return (s_shown_mode == DISP_WALL_ANIM) ? "a" : "s";
}
