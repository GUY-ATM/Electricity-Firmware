#include "ui_theme.h"
#include "fw_log.h"

#include <Arduino.h>
#include <Preferences.h>
#include <math.h>

static lv_obj_t *s_ear2  = NULL;
static lv_obj_t *s_level = NULL;

static uint32_t s_rgb = UI_THEME_DEFAULT_RGB;
/* 以屏幕当前颜色作为下一次过渡的起点。 */
static int32_t  s_shown = (int32_t)UI_THEME_DEFAULT_RGB;

static Preferences s_prefs;
static bool s_prefs_ok = false;

#define NVS_NS       "ui_theme"
#define NVS_RGB      "rgb"
#define NVS_SCHEMA   "conf_ver"
#define NVS_CAL_SAT  "m_sat"
#define NVS_CAL_LGT  "m_light"
#define NVS_CAL_GAM  "m_gamma"
#define NVS_CAL_R    "m_r"
#define NVS_CAL_G    "m_g"
#define NVS_CAL_B    "m_b"

#define NVS_SCHEMA_CUR          2u

#define UI_THEME_LEGACY_DEFAULT_RGB  0x03A9F4u

static ui_theme_cal_t s_cal = {
    UI_THEME_CAL_DEFAULT_SAT,
    UI_THEME_CAL_DEFAULT_LIGHT,
    UI_THEME_CAL_DEFAULT_GAMMA,
    UI_THEME_CAL_DEFAULT_R,
    UI_THEME_CAL_DEFAULT_G,
    UI_THEME_CAL_DEFAULT_B,
};

static uint32_t s_map_in  = 0xFFFFFFFFu;
static uint32_t s_map_out = 0;

static float s_srgb2lin[256];
static bool  s_tables_ready = false;

static void build_tables(void)
{
    if (s_tables_ready) return;
    for (int i = 0; i < 256; i++) {
        float c = (float)i / 255.0f;

        s_srgb2lin[i] = (c <= 0.04045f)
                            ? (c / 12.92f)
                            : powf((c + 0.055f) / 1.055f, 2.4f);
    }
    s_tables_ready = true;
}

static uint8_t lin_to_srgb8(float v)
{
    if (v <= 0.0f) return 0;
    if (v >= 1.0f) return 255;
    float s = (v <= 0.0031308f)
                  ? (v * 12.92f)
                  : (1.055f * powf(v, 1.0f / 2.4f) - 0.055f);
    int i = (int)(s * 255.0f + 0.5f);
    if (i < 0) i = 0;
    if (i > 255) i = 255;
    return (uint8_t)i;
}

static void lin_to_oklab(float r, float g, float b, float *L, float *A, float *B)
{
    float l = 0.4122214708f * r + 0.5363325363f * g + 0.0514459929f * b;
    float m = 0.2119034982f * r + 0.6806995451f * g + 0.1073969566f * b;
    float s = 0.0883024619f * r + 0.2817188376f * g + 0.6299787005f * b;

    float l_ = cbrtf(l);
    float m_ = cbrtf(m);
    float s_ = cbrtf(s);

    *L = 0.2104542553f * l_ + 0.7936177850f * m_ - 0.0040720468f * s_;
    *A = 1.9779984951f * l_ - 2.4285922050f * m_ + 0.4505937099f * s_;
    *B = 0.0259040371f * l_ + 0.7827717662f * m_ - 0.8086757660f * s_;
}

static void oklab_to_lin(float L, float A, float B, float *r, float *g, float *b)
{
    float l_ = L + 0.3963377774f * A + 0.2158037573f * B;
    float m_ = L - 0.1055613458f * A - 0.0638541728f * B;
    float s_ = L - 0.0894841775f * A - 1.2914855480f * B;

    float l = l_ * l_ * l_;
    float m = m_ * m_ * m_;
    float s = s_ * s_ * s_;

    *r =  4.0767416621f * l - 3.3077115913f * m + 0.2309699292f * s;
    *g = -1.2684380046f * l + 2.6097574011f * m - 0.3413193965f * s;
    *b = -0.0041960863f * l - 0.7034186147f * m + 1.7076147010f * s;
}

static uint8_t quantize5(uint8_t v)
{
    int code = ((int)v * 31 + 127) / 255;
    int back = (code * 255 + 15) / 31;
    if (back > 255) back = 255;
    return (uint8_t)back;
}

static uint8_t quantize6(uint8_t v)
{
    int code = ((int)v * 63 + 127) / 255;
    int back = (code * 255 + 31) / 63;
    if (back > 255) back = 255;
    return (uint8_t)back;
}

static int16_t clamp_i16(int v, int lo, int hi)
{
    if (v < lo) return (int16_t)lo;
    if (v > hi) return (int16_t)hi;
    return (int16_t)v;
}

static void cal_sanitize(ui_theme_cal_t *c)
{
    c->sat    = clamp_i16(c->sat,    UI_THEME_CAL_SAT_MIN,   UI_THEME_CAL_SAT_MAX);
    c->light  = clamp_i16(c->light,  UI_THEME_CAL_LIGHT_MIN, UI_THEME_CAL_LIGHT_MAX);
    c->gamma  = clamp_i16(c->gamma,  UI_THEME_CAL_GAMMA_MIN, UI_THEME_CAL_GAMMA_MAX);
    c->gain_r = clamp_i16(c->gain_r, UI_THEME_CAL_GAIN_MIN,  UI_THEME_CAL_GAIN_MAX);
    c->gain_g = clamp_i16(c->gain_g, UI_THEME_CAL_GAIN_MIN,  UI_THEME_CAL_GAIN_MAX);
    c->gain_b = clamp_i16(c->gain_b, UI_THEME_CAL_GAIN_MIN,  UI_THEME_CAL_GAIN_MAX);
}

uint32_t ui_theme_map_rgb(uint32_t srgb)
{
    srgb &= 0xFFFFFFu;
    if (srgb == s_map_in) {
        return s_map_out;
    }

    build_tables();

    float r = s_srgb2lin[(srgb >> 16) & 0xFF];
    float g = s_srgb2lin[(srgb >> 8) & 0xFF];
    float b = s_srgb2lin[srgb & 0xFF];

    float L, A, B;
    lin_to_oklab(r, g, b, &L, &A, &B);

    L *= (float)s_cal.light / 1000.0f;
    A *= (float)s_cal.sat   / 1000.0f;
    B *= (float)s_cal.sat   / 1000.0f;
    if (L < 0.0f) L = 0.0f;
    if (L > 1.0f) L = 1.0f;

    oklab_to_lin(L, A, B, &r, &g, &b);

    r *= (float)s_cal.gain_r / 1000.0f;
    g *= (float)s_cal.gain_g / 1000.0f;
    b *= (float)s_cal.gain_b / 1000.0f;

    float e = (float)s_cal.gamma / 1000.0f;
    if (e > 0.01f && e != 1.0f) {
        if (r > 0.0f) r = powf(r, e);
        if (g > 0.0f) g = powf(g, e);
        if (b > 0.0f) b = powf(b, e);
    }

    uint8_t r8 = quantize5(lin_to_srgb8(r));
    uint8_t g8 = quantize6(lin_to_srgb8(g));
    uint8_t b8 = quantize5(lin_to_srgb8(b));

    s_map_out = ((uint32_t)r8 << 16) | ((uint32_t)g8 << 8) | (uint32_t)b8;
    s_map_in  = srgb;
    return s_map_out;
}

static void theme_color_exec(void *var, int32_t v)
{
    (void)var;

    s_shown = v;
    lv_color_t c = lv_color_hex(ui_theme_map_rgb((uint32_t)v));

    if (s_ear2 != NULL && lv_obj_is_valid(s_ear2)) {
        lv_obj_set_style_bg_color(s_ear2, c, LV_PART_MAIN | LV_STATE_DEFAULT);
    }
    if (s_level != NULL && lv_obj_is_valid(s_level)) {
        lv_obj_set_style_bg_color(s_level, c, LV_PART_MAIN | LV_STATE_DEFAULT);
    }
}

static void theme_anim_stop(void)
{
    if (s_level != NULL) {
        lv_anim_delete(s_level, theme_color_exec);
    }
}

static void theme_apply_now(uint32_t rgb)
{
    theme_color_exec(NULL, (int32_t)rgb);
}

static void theme_fade_to(uint32_t to, uint32_t duration_ms)
{
    if (s_level == NULL) {
        return;
    }
    if (duration_ms == 0) {
        theme_apply_now(to);
        return;
    }

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, s_level);
    lv_anim_set_exec_cb(&a, theme_color_exec);
    lv_anim_set_values(&a, s_shown, (int32_t)to);
    lv_anim_set_duration(&a, duration_ms);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in_out);
    lv_anim_start(&a);
}

static void cal_load_from_nvs(void)
{
    if (!s_prefs_ok) return;

    s_cal.sat    = (int16_t)s_prefs.getShort(NVS_CAL_SAT, UI_THEME_CAL_DEFAULT_SAT);
    s_cal.light  = (int16_t)s_prefs.getShort(NVS_CAL_LGT, UI_THEME_CAL_DEFAULT_LIGHT);
    s_cal.gamma  = (int16_t)s_prefs.getShort(NVS_CAL_GAM, UI_THEME_CAL_DEFAULT_GAMMA);
    s_cal.gain_r = (int16_t)s_prefs.getShort(NVS_CAL_R,   UI_THEME_CAL_DEFAULT_R);
    s_cal.gain_g = (int16_t)s_prefs.getShort(NVS_CAL_G,   UI_THEME_CAL_DEFAULT_G);
    s_cal.gain_b = (int16_t)s_prefs.getShort(NVS_CAL_B,   UI_THEME_CAL_DEFAULT_B);
    cal_sanitize(&s_cal);
}

static void cal_save_to_nvs(void)
{
    if (!s_prefs_ok) return;
    s_prefs.putShort(NVS_CAL_SAT, s_cal.sat);
    s_prefs.putShort(NVS_CAL_LGT, s_cal.light);
    s_prefs.putShort(NVS_CAL_GAM, s_cal.gamma);
    s_prefs.putShort(NVS_CAL_R,   s_cal.gain_r);
    s_prefs.putShort(NVS_CAL_G,   s_cal.gain_g);
    s_prefs.putShort(NVS_CAL_B,   s_cal.gain_b);
}

static void cal_write_nvs(const ui_theme_cal_t *c)
{
    if (!s_prefs_ok || c == NULL) return;
    s_prefs.putShort(NVS_CAL_SAT, c->sat);
    s_prefs.putShort(NVS_CAL_LGT, c->light);
    s_prefs.putShort(NVS_CAL_GAM, c->gamma);
    s_prefs.putShort(NVS_CAL_R,   c->gain_r);
    s_prefs.putShort(NVS_CAL_G,   c->gain_g);
    s_prefs.putShort(NVS_CAL_B,   c->gain_b);
}

void ui_theme_init(lv_obj_t *ear2, lv_obj_t *level)
{
    s_ear2  = ear2;
    s_level = level;

    build_tables();

    /* 上电先从 NVS 恢复配色与校准。 */

    uint32_t rgb = UI_THEME_DEFAULT_RGB;
    s_prefs_ok = s_prefs.begin(NVS_NS, false);
    if (s_prefs_ok) {
        rgb = s_prefs.getUInt(NVS_RGB, UI_THEME_DEFAULT_RGB) & 0xFFFFFFu;

        uint8_t ver = s_prefs.getUChar(NVS_SCHEMA, 0);
        if (ver < NVS_SCHEMA_CUR) {
            if (rgb == UI_THEME_LEGACY_DEFAULT_RGB && rgb != UI_THEME_DEFAULT_RGB) {
                rgb = UI_THEME_DEFAULT_RGB;
                s_prefs.putUInt(NVS_RGB, rgb);
                LOGVLN("[ui] 配色迁移: 旧默认蓝 -> 白色默认");
            }
            s_prefs.putUChar(NVS_SCHEMA, (uint8_t)NVS_SCHEMA_CUR);
        }
    }
    cal_load_from_nvs();

    s_rgb   = rgb & 0xFFFFFFu;
    s_shown = (int32_t)s_rgb;
    s_map_in = 0xFFFFFFFFu;
    theme_apply_now(s_rgb);

    LOGV("[ui] 电池配色 #%06lX -> 面板 #%06lX (NVS %s)\n",
         (unsigned long)s_rgb,
         (unsigned long)ui_theme_map_rgb(s_rgb),
         s_prefs_ok ? "ok" : "不可用");
    LOGV("[ui] 校准 sat=%d light=%d gamma=%d rgb=%d/%d/%d (x1000)\n",
         (int)s_cal.sat, (int)s_cal.light, (int)s_cal.gamma,
         (int)s_cal.gain_r, (int)s_cal.gain_g, (int)s_cal.gain_b);
}

void ui_theme_set_rgb(uint32_t rgb, uint32_t duration_ms)
{
    rgb &= 0xFFFFFFu;

    bool changed = (rgb != s_rgb);
    s_rgb = rgb;
    if (s_prefs_ok && changed) {

        s_prefs.putUInt(NVS_RGB, rgb);
    }

    if (s_level == NULL) {
        return;
    }

    if (!changed) {

        if (s_shown != (int32_t)rgb) {
            theme_anim_stop();
            theme_apply_now(rgb);
        }
        LOGV("[ui] 配色未变 #%06lX, 跳过动画\n", (unsigned long)rgb);
        return;
    }

    theme_anim_stop();
    theme_fade_to(rgb, duration_ms);

    LOGV("[ui] 配色 #%06lX -> #%06lX (面板 #%06lX), %lums\n",
         (unsigned long)(uint32_t)s_shown,
         (unsigned long)rgb,
         (unsigned long)ui_theme_map_rgb(rgb),
         (unsigned long)duration_ms);
}

uint32_t ui_theme_get_rgb(void)
{
    return s_rgb;
}

void ui_theme_set_cal(const ui_theme_cal_t *cal)
{
    ui_theme_cal_t next;
    if (cal == NULL) {
        next.sat    = UI_THEME_CAL_DEFAULT_SAT;
        next.light  = UI_THEME_CAL_DEFAULT_LIGHT;
        next.gamma  = UI_THEME_CAL_DEFAULT_GAMMA;
        next.gain_r = UI_THEME_CAL_DEFAULT_R;
        next.gain_g = UI_THEME_CAL_DEFAULT_G;
        next.gain_b = UI_THEME_CAL_DEFAULT_B;
    } else {
        next = *cal;
    }
    cal_sanitize(&next);

    bool changed = (next.sat != s_cal.sat) || (next.light != s_cal.light) ||
                   (next.gamma != s_cal.gamma) || (next.gain_r != s_cal.gain_r) ||
                   (next.gain_g != s_cal.gain_g) || (next.gain_b != s_cal.gain_b);

    s_cal = next;
    s_map_in = 0xFFFFFFFFu;

    if (changed) {
        cal_save_to_nvs();
    }

    if (s_level != NULL) {
        theme_anim_stop();
        theme_apply_now(s_rgb);
    }

    LOGV("[ui] 校准 sat=%d light=%d gamma=%d rgb=%d/%d/%d -> 面板 #%06lX\n",
         (int)s_cal.sat, (int)s_cal.light, (int)s_cal.gamma,
         (int)s_cal.gain_r, (int)s_cal.gain_g, (int)s_cal.gain_b,
         (unsigned long)ui_theme_map_rgb(s_rgb));
}

void ui_theme_get_cal(ui_theme_cal_t *out)
{
    if (out != NULL) {
        *out = s_cal;
    }
}

void ui_theme_save_rgb(uint32_t rgb)
{
    rgb &= 0xFFFFFFu;

    if (s_prefs_ok && rgb != s_prefs.getUInt(NVS_RGB, UI_THEME_DEFAULT_RGB)) {
        s_prefs.putUInt(NVS_RGB, rgb);
    }

    LOGV("[ui] 休眠中：配色 #%06lX 只存 NVS，屏幕保持 #%06lX（重新上电生效）\n",
         (unsigned long)rgb, (unsigned long)s_rgb);
}

void ui_theme_save_cal(ui_theme_cal_t *cal)
{
    if (cal == NULL) return;

    /* 原地钳制参数，让调用方回传实际写入值。 */

    cal_sanitize(cal);
    cal_write_nvs(cal);

    LOGV("[ui] 休眠中：校准 %d,%d,%d,%d,%d,%d 只存 NVS（重新上电生效）\n",
         (int)cal->sat, (int)cal->light, (int)cal->gamma,
         (int)cal->gain_r, (int)cal->gain_g, (int)cal->gain_b);
}
