#include "screen_button.h"
#include "fw_log.h"

/* 内部上拉，低电平表示按下。 */
#define BTN_LEVEL_DOWN  LOW

typedef struct {
    uint8_t  pin;
    bool     raw_down;
    bool     stable_down;
    uint32_t change_ms;
    bool     reported;
    const char *name;
} btn_t;

static btn_t s_wall  = { BTN_WALL_PIN,  false, false, 0, false, "GPIO1（壁纸/下一曲）" };
static btn_t s_power = { BTN_POWER_PIN, false, false, 0, false, "GPIO2（熄屏键）" };

static void btn_begin(btn_t *b)
{
    pinMode(b->pin, INPUT_PULLUP);
    /* 上电已按住时不触发按下事件。 */

    b->raw_down    = (digitalRead(b->pin) == BTN_LEVEL_DOWN);
    b->stable_down = b->raw_down;
    b->reported    = b->raw_down;
    b->change_ms   = millis();

    LOGI("[btn] %s 已配置为上拉输入（按下接地），当前%s\n",
         b->name, b->raw_down ? "按下" : "松开");
}

static bool btn_poll(btn_t *b)
{
    uint32_t now = millis();
    bool down = (digitalRead(b->pin) == BTN_LEVEL_DOWN);

    if (down != b->raw_down) {
        b->raw_down  = down;
        b->change_ms = now;
        return false;
    }

    if ((uint32_t)(now - b->change_ms) < BTN_DEBOUNCE_MS) return false;
    if (down == b->stable_down) return false;

    b->stable_down = down;
    if (down) {
        if (!b->reported) {
            b->reported = true;
            return true;
        }
    } else {
        b->reported = false;
    }
    return false;
}

void screen_button_init(void)
{
    btn_begin(&s_wall);
    btn_begin(&s_power);
}

bool screen_button_wall_pressed(void)
{
    return btn_poll(&s_wall);
}

bool screen_button_power_pressed(void)
{
    return btn_poll(&s_power);
}

bool screen_button_wall_is_down(void)
{
    return digitalRead(BTN_WALL_PIN) == BTN_LEVEL_DOWN;
}
