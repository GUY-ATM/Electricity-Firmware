#ifndef BATTERY_FIRMWARE_CONFIG_H
#define BATTERY_FIRMWARE_CONFIG_H

/* 固件版本与串口 */
/* 1 = 江夏版，0 = 社区版；仍允许编译参数覆盖。 */
#ifndef FW_EDITION
#define FW_EDITION 0
#endif
/* 串口日志：true = 详细；false = 精简（关闭详细日志，保留常规信息和错误）。 */
#define FW_LOG_VERBOSE false
#define FW_SERIAL_BAUD               115200

/* 江夏版：Wi-Fi 与房间仅由 App 通过 BLE 配置，固件不内置默认值。 */
/* 宿舍满电容量（度 / kWh）。 */
#define BATTERY_CAPACITY_KWH         80.0f
/* 轮询默认值（毫秒）；单次取数模式不按此值持续轮询。 */
#define BATTERY_POLL_INTERVAL_MS     3600000UL

/* 江夏版：取数与休眠（毫秒；重试窗口须短于空闲休眠） */
/* 1 = 开机取一次；0 = 按间隔轮询。 */
#define BATTERY_ONESHOT_FETCH        1
#define BATTERY_SLEEP_IDLE_MS        120000UL
#define BATTERY_BOOT_FETCH_WINDOW_MS 90000UL
#define BATTERY_ONESHOT_RETRY_MS     8000UL

/* 屏幕与背光（亮度为 0–100%；已保存亮度优先） */
#define FW_SCREEN_BRIGHTNESS         100
#define LEVEL_ANIM_MS                2800
#define BATT_DESIGNER_INTRO          0
/* 亮度设为 0 时，按键唤醒的兜底亮度。 */
#define BL_DEFAULT_ON                20
#define BL_FADE_FULL_MS              600
#define BL_FADE_OFF_MIN_MS           300
#define BL_WAKE_MS                   100

/* 电池配色与液面（有 NVS 配置时优先使用） */
#define UI_THEME_DEFAULT_RGB         0xFFFFFFu
#define UI_THEME_CAL_DEFAULT_SAT     1000
#define UI_THEME_CAL_DEFAULT_LIGHT   1000
#define UI_THEME_CAL_DEFAULT_GAMMA   1000
#define UI_THEME_CAL_DEFAULT_R       1000
#define UI_THEME_CAL_DEFAULT_G       1000
#define UI_THEME_CAL_DEFAULT_B       1000
/* LIQUID_FIT_SHELL = 风格1，LIQUID_FIT_GAP = 风格2。 */
#define LIQUID_FIT_DEFAULT           LIQUID_FIT_SHELL

/* 底部氛围灯（亮度、方向和流光可由 App 覆盖） */
#define AMB_BRIGHT_PCT               30
/* 出厂灯带方向：0 = 不反转，1 = 反转。 */
#define AMB_REVERSE_DEF              0
/* 流光亮度幅度（0–60%）。 */
#define AMB_FLOW_AMP_DEF             24
/* 流光周期（1500–6000 ms）。 */
#define AMB_FLOW_MS_DEF              3700
/* 色相摆幅（0–40°）。 */
#define AMB_HUE_DEG_DEF              12
#define AMB_DEBUG 0

/* 媒体页显示（转速：度/秒；时间：毫秒） */
#define MV_ROT_DPS                   20
#define MV_FRAME_MS                  33

/* 按键与板载电池（毫秒） */
#define BTN_DEBOUNCE_MS              20
#define VBAT_READ_INTERVAL_MS        30000UL

#endif
