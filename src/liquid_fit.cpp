#include "liquid_fit.h"

#include <Preferences.h>
#include <string.h>

#include "fw_log.h"

namespace {

struct geo_t {
    int32_t x, y, w, h, radius;
};

constexpr geo_t GEO_SHELL = { 10, 25, 152, 287, 26 };

constexpr geo_t GEO_GAP   = { 14, 29, 144, 279, 20 };

const char *PREFS_NS  = "liquid_fit";
const char *PREFS_KEY = "full";

lv_obj_t     *s_level = nullptr;
liquid_fit_t  s_mode  = LIQUID_FIT_DEFAULT;

constexpr const char *TAG = "lfit";

inline const geo_t &geo_of(liquid_fit_t m) {
    return m == LIQUID_FIT_GAP ? GEO_GAP : GEO_SHELL;
}

void apply_geo(const geo_t &g) {
    if (s_level == nullptr) return;
    lv_obj_set_x(s_level, g.x);
    lv_obj_set_y(s_level, g.y);
    lv_obj_set_width(s_level, g.w);
    lv_obj_set_height(s_level, g.h);

    lv_obj_set_style_radius(s_level, g.radius, LV_PART_MAIN | LV_STATE_DEFAULT);
}

bool load_from_nvs(liquid_fit_t *out) {
    Preferences p;

    if (!p.begin(PREFS_NS, true)) return false;
    uint8_t v = p.getUChar(PREFS_KEY, (uint8_t)LIQUID_FIT_DEFAULT);
    p.end();
    *out = (v == (uint8_t)LIQUID_FIT_GAP) ? LIQUID_FIT_GAP : LIQUID_FIT_SHELL;
    return true;
}

void save_to_nvs(liquid_fit_t m) {
    Preferences p;
    if (!p.begin(PREFS_NS, false)) {
        LOGE("[%s] NVS 打不开，档位只在本机内存生效\n", TAG);
        return;
    }
    p.putUChar(PREFS_KEY, (uint8_t)m);
    p.end();
}

}

void liquid_fit_init(lv_obj_t *between, lv_obj_t *black) {
    (void)black;

    s_level = between;

    liquid_fit_t saved = LIQUID_FIT_DEFAULT;
    if (!load_from_nvs(&saved)) saved = LIQUID_FIT_DEFAULT;
    s_mode = saved;

    /* 背光亮起前直接应用几何。 */
    apply_geo(geo_of(s_mode));

    LOGI("[%s] 液面贴合方式 = %s\n", TAG, liquid_fit_tag(s_mode));

    if (between != nullptr && lv_obj_is_valid(between)) {
        lv_obj_invalidate(between);
    }
}

liquid_fit_t liquid_fit_set(liquid_fit_t mode) {
    if (mode != LIQUID_FIT_GAP) mode = LIQUID_FIT_SHELL;

    if (mode != s_mode) {
        s_mode = mode;
        /* 只改液柱几何，遮罩高度保留当前电量。 */

        apply_geo(geo_of(s_mode));
        if (s_level != nullptr && lv_obj_is_valid(s_level)) {
            lv_obj_invalidate(s_level);
        }
        LOGI("[%s] 液面贴合方式 -> %s（已写 NVS）\n", TAG, liquid_fit_tag(s_mode));
    }
    save_to_nvs(s_mode);
    return s_mode;
}

liquid_fit_t liquid_fit_get(void) {
    return s_mode;
}

const char *liquid_fit_tag(liquid_fit_t mode) {
    return mode == LIQUID_FIT_GAP ? LIQUID_FIT_TAG_GAP : LIQUID_FIT_TAG_SHELL;
}

const char *liquid_fit_code(liquid_fit_t mode) {
    return mode == LIQUID_FIT_GAP ? LIQUID_FIT_CODE_GAP : LIQUID_FIT_CODE_SHELL;
}

bool liquid_fit_parse(const char *tag, liquid_fit_t *out) {
    if (tag == nullptr || out == nullptr) return false;

    if (strcmp(tag, LIQUID_FIT_TAG_SHELL) == 0 || tag[0] == '\0') {
        *out = LIQUID_FIT_SHELL;
        return true;
    }
    if (strcmp(tag, LIQUID_FIT_TAG_GAP) == 0) {
        *out = LIQUID_FIT_GAP;
        return true;
    }

    if (tag[0] == 's' && tag[1] == '\0') { *out = LIQUID_FIT_SHELL; return true; }
    if (tag[0] == 'g' && tag[1] == '\0') { *out = LIQUID_FIT_GAP;   return true; }

    if (tag[0] == '0' && tag[1] == '\0') { *out = LIQUID_FIT_SHELL; return true; }
    if (tag[0] == '1' && tag[1] == '\0') { *out = LIQUID_FIT_GAP;   return true; }
    return false;
}
