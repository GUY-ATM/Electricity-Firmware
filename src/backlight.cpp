#include "backlight.h"
#include "../firmware_config.h"
#include "fw_log.h"

#define BL_PWM_FREQ  20000
#define BL_PWM_RES   8

/* 亮屏先保持黑屏供上层重绘，再淡入。 */

#define BL_WAKE_TOTAL_MS    620
#define BL_WAKE_FADE_MIN_MS 240
#define BL_WAKE_FADE_MAX_MS 480

#define BL_WAKE_DARK_MIN_MS 140

static const bool BL_WAKE_CURVE_ON = true;

static bool     g_pwm_ok = false;

static int      s_base = FW_SCREEN_BRIGHTNESS;
static int      s_cur  = 0;
static int      s_from = 0;
static int      s_to   = 0;
static uint32_t s_t0   = 0;
static uint32_t s_dur  = 0;

static uint8_t  s_curve = 0;
static bool     s_off  = false;

static bool     s_wake_armed = false;
static uint32_t s_wake_t0    = 0;
static uint32_t s_wake_dark  = 0;
static uint32_t s_wake_fade  = 0;
static int      s_wake_to    = 0;

static void   (*s_prepare_cb)(void) = NULL;

void backlight_gpio_off_raw(void)
{
    pinMode(BL_PIN, OUTPUT);
    digitalWrite(BL_PIN, LOW);
}

static void bl_write(int percent)
{
    if (percent < 0)   percent = 0;
    if (percent > 100) percent = 100;
    const uint32_t duty = (uint32_t)percent * 255u / 100u;

    if (g_pwm_ok) {
        ledcWrite(BL_PIN, duty);
    } else {

        digitalWrite(BL_PIN, duty > 0 ? HIGH : LOW);
    }
}

bool backlight_init(void)
{
    ledcDetach(BL_PIN);
    g_pwm_ok = ledcAttach(BL_PIN, BL_PWM_FREQ, BL_PWM_RES);
    if (!g_pwm_ok) {
        LOGE("[bl] ledcAttach(GPIO%d) 失败, 退化为开关控制, 检查引脚是否被占用\n", BL_PIN);
        pinMode(BL_PIN, OUTPUT);
        digitalWrite(BL_PIN, LOW);
        return false;
    }
    ledcWrite(BL_PIN, 0);
    s_cur = 0;
    s_from = s_to = 0;
    s_dur = 0;
    LOGI("[bl] LEDC 已接管 GPIO%d (%dHz, %dbit)\n",
         BL_PIN, (int)BL_PWM_FREQ, (int)BL_PWM_RES);
    return true;
}

static uint32_t bl_dur_for(int delta)
{
    if (delta < 0) delta = -delta;
    const uint32_t d = (uint32_t)delta * BL_FADE_FULL_MS / 100u;
    return (d == 0) ? 1u : d;
}

static uint32_t bl_dur_for_off(int from)
{
    const uint32_t d = bl_dur_for(from);
    return (d < BL_FADE_OFF_MIN_MS) ? BL_FADE_OFF_MIN_MS : d;
}

static void bl_ramp_to(int target, uint32_t dur)
{
    if (target < 0)   target = 0;
    if (target > 100) target = 100;

    s_from = s_cur;
    s_to   = target;
    s_t0   = millis();
    s_dur  = dur;
    s_curve = 0;

    if (dur == 0 || s_from == target) {

        s_dur = 0;
        if (s_cur != target) {
            s_cur = target;
            bl_write(s_cur);
        }
    }
}

static void bl_arm_wake(int target)
{
    if (target < 1) {

        s_wake_armed = false;
        s_dur = 0;
        if (s_cur != 0) { s_cur = 0; bl_write(0); }
        return;
    }

    uint32_t fade = BL_WAKE_FADE_MIN_MS +
        ((uint32_t)(BL_WAKE_FADE_MAX_MS - BL_WAKE_FADE_MIN_MS) * (uint32_t)target) / 100u;

    uint32_t total = BL_WAKE_TOTAL_MS;
    if (fade > total - BL_WAKE_DARK_MIN_MS) {
        fade  = total - BL_WAKE_DARK_MIN_MS;
        total = fade + BL_WAKE_DARK_MIN_MS;
    }

    s_wake_to   = target;
    s_wake_fade = fade;
    s_wake_dark = total - fade;
    s_wake_t0   = millis();
    s_wake_armed = true;

    s_dur = 0;
    s_from = s_to = 0;
    if (s_cur != 0) { s_cur = 0; bl_write(0); }

    if (s_prepare_cb != NULL) s_prepare_cb();

    LOGI("[bl] 亮屏：黑屏 %lu ms（准备页面）→ 淡入 %lu ms → %d%%，总 %lu ms\n",
         (unsigned long)s_wake_dark, (unsigned long)s_wake_fade,
         s_wake_to, (unsigned long)total);
}

void backlight_tick(void)
{
    /* 黑屏等待须提前返回，不走普通渐变。 */

    if (s_wake_armed) {
        const uint32_t held = (uint32_t)(millis() - s_wake_t0);
        if (held < s_wake_dark) return;
        s_wake_armed = false;
        bl_ramp_to(s_wake_to, s_wake_fade);

        s_curve = BL_WAKE_CURVE_ON ? 1 : 0;

    }

    if (s_dur == 0) return;

    const uint32_t el = (uint32_t)(millis() - s_t0);
    int v;
    if (el >= s_dur) {
        v = s_to;
        s_dur = 0;
    } else if (s_curve == 1 && s_to > s_from) {

        v = s_from + (int)(((int32_t)(s_to - s_from) * (int32_t)el * (int32_t)el) /
                           ((int32_t)s_dur * (int32_t)s_dur));
    } else if (s_curve == 2 && s_to < s_from) {

        const int32_t d = (int32_t)(s_from - s_to);
        v = s_to + (int)(d - d * (int32_t)el * (int32_t)(2 * (int32_t)s_dur - (int32_t)el) /
                             ((int32_t)s_dur * (int32_t)s_dur));
    } else {

        v = s_from + (int)(((int32_t)(s_to - s_from) * (int32_t)el) / (int32_t)s_dur);
    }
    if (v != s_cur) {
        s_cur = v;
        bl_write(s_cur);
    }
}

void backlight_set(int percent)
{
    if (percent < 0)   percent = 0;
    if (percent > 100) percent = 100;
    s_base = percent;

    /* 熄屏期间只记录亮度，不点亮屏幕。 */

    if (s_off) return;

    if (s_wake_armed) {
        s_wake_to = s_base;
        return;
    }

    bl_ramp_to(s_base, bl_dur_for(s_base - s_cur));
}

void backlight_set_now(int percent)
{
    if (percent < 0)   percent = 0;
    if (percent > 100) percent = 100;
    s_base = percent;
    if (s_off) return;

    s_wake_armed = false;
    s_dur  = 0;
    s_from = s_to = percent;
    if (s_cur != percent) {
        s_cur = percent;
        bl_write(s_cur);
    }
}

void backlight_toggle(void)
{
    if (!s_off) {
        /* 黑屏窗口再按一次即取消唤醒。 */

        if (s_wake_armed) {
            s_wake_armed = false;
            s_dur  = 0;
            s_off  = true;
            if (s_cur != 0) { s_cur = 0; bl_write(0); }
            LOGILN("[bl] 亮屏取消：黑屏窗口内再次按键，保持熄屏");
            return;
        }

        s_off = true;
        const uint32_t dur = bl_dur_for_off(s_cur);
        bl_ramp_to(0, dur);
        s_curve = 2;
        LOGI("[bl] 熄屏：%d%% → 0，淡出 %lu ms\n",
             s_from, (unsigned long)dur);
    } else {
        const int on = (s_base > 0) ? s_base : BL_DEFAULT_ON;
        s_off = false;

        bl_arm_wake(on);
    }
}

bool backlight_is_off(void)
{
    return s_off;
}

void backlight_wake(void)
{
    /* 切页须在 s_off 判断前打断黑屏窗口。 */

    if (s_wake_armed) {
        s_wake_armed = false;
        bl_ramp_to((s_base > 0) ? s_base : BL_DEFAULT_ON, BL_WAKE_MS);
        LOGVLN("[bl] 黑屏窗口内发生页面切换，改走 100 ms 快档");
        return;
    }

    if (!s_off) return;

    const int on = (s_base > 0) ? s_base : BL_DEFAULT_ON;
    s_off = false;
    bl_ramp_to(on, BL_WAKE_MS);
    LOGV("[bl] 熄屏中发生页面切换，%d ms 快速点亮到 %d%%\n",
         (int)BL_WAKE_MS, on);
}

void backlight_set_wake_prepare_cb(void (*cb)(void))
{
    s_prepare_cb = cb;
}

int backlight_get(void)
{
    return s_cur;
}
