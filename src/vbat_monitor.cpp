#include "vbat_monitor.h"
#include "fw_log.h"

static bool     g_inited       = false;
static bool     g_valid        = false;
static int      g_mv           = -1;
static int      g_percent      = -1;
static uint32_t g_last_read_ms = 0;
static int      g_last_log_pct = -1;

static const uint16_t kCurveMv[] = {
    4200, 4100, 4000, 3930, 3870, 3820, 3780, 3750, 3720, 3680, 3600, 3450, 3300
};
static const uint8_t kCurvePct[] = {
    100,  92,   82,   72,   62,   50,   42,   33,   25,   15,   8,    3,    0
};
static const int kCurveCount = (int)(sizeof(kCurveMv) / sizeof(kCurveMv[0]));

static int mv_to_percent(int mv)
{
    if (mv >= (int)kCurveMv[0]) return 100;
    if (mv <= (int)kCurveMv[kCurveCount - 1]) return 0;

    for (int i = 0; i < kCurveCount - 1; i++) {
        const int hi = (int)kCurveMv[i];
        const int lo = (int)kCurveMv[i + 1];
        if (mv <= hi && mv >= lo) {
            const int pHi = (int)kCurvePct[i];
            const int pLo = (int)kCurvePct[i + 1];
            const int span = hi - lo;
            const int num = (mv - lo) * (pHi - pLo);

            return pLo + (num + span / 2) / span;
        }
    }
    return 0;
}

static void sort_i32(int *v, int n)
{
    for (int i = 1; i < n; i++) {
        const int key = v[i];
        int j = i - 1;
        while (j >= 0 && v[j] > key) {
            v[j + 1] = v[j];
            j--;
        }
        v[j + 1] = key;
    }
}

static int sample_pin_burst(void)
{
    /* 先丢弃一次 ADC 读数，让采样电容稳定。 */

    (void)analogReadMilliVolts(VBAT_ADC_PIN);

    int v[VBAT_INNER];
    for (int i = 0; i < VBAT_INNER; i++) {
        v[i] = (int)analogReadMilliVolts(VBAT_ADC_PIN);
    }
    sort_i32(v, VBAT_INNER);

    int sum = 0, n = 0;
    for (int i = VBAT_TRIM; i < VBAT_INNER - VBAT_TRIM; i++) {
        sum += v[i];
        n++;
    }
    if (n <= 0) return -1;
    return sum / n;
}

static int sample_battery_mv(void)
{
    int v[VBAT_BURSTS];
    for (int b = 0; b < VBAT_BURSTS; b++) {
        if (b > 0) delay(VBAT_BURST_GAP_MS);
        const int pin = sample_pin_burst();
        if (pin < 0) return -1;
        v[b] = pin;
    }
    sort_i32(v, VBAT_BURSTS);

    const int pin_mv = v[VBAT_BURSTS / 2];
    const float ratio = (VBAT_R_TOP_OHM + VBAT_R_BOTTOM_OHM) / VBAT_R_BOTTOM_OHM;
    const int battery_mv = (int)((float)pin_mv * ratio + 0.5f);
    static bool logged = false;
    if (!logged) {
        logged = true;
        LOGI("[vbat] GPIO%d 分压中点 %d mV -> 电池 %d mV\n",
             (int)VBAT_ADC_PIN, pin_mv, battery_mv);
    }
    return battery_mv;
}

static int s_hist[VBAT_HIST_N];
static int s_hist_cnt = 0;
static int s_hist_pos = 0;

static void hist_push(int mv)
{
    s_hist[s_hist_pos] = mv;
    s_hist_pos = (s_hist_pos + 1) % VBAT_HIST_N;
    if (s_hist_cnt < VBAT_HIST_N) s_hist_cnt++;
}

static int hist_median(void)
{
    if (s_hist_cnt <= 0) return -1;
    int tmp[VBAT_HIST_N];
    for (int i = 0; i < s_hist_cnt; i++) tmp[i] = s_hist[i];
    sort_i32(tmp, s_hist_cnt);
    return tmp[s_hist_cnt / 2];
}

static void vbat_update(void)
{
    const int raw = sample_battery_mv();
    g_last_read_ms = millis();

    if (raw < 0) {
        g_valid = false;
        g_mv = -1;
        g_percent = -1;
        return;
    }

    hist_push(raw);
    const int med = hist_median();

    if (med < VBAT_MIN_VALID_MV) {

        if (g_valid) {
            LOGE("[vbat] 电压异常: %d mV（中值 %d mV 低于 %d mV，视为未接电池）\n",
                 raw, med, (int)VBAT_MIN_VALID_MV);
        }
        g_valid = false;
        g_mv = med;
        g_percent = -1;
        return;
    }

    /* 单次异常且中值未变时，不采信该次读数。 */

    if (g_valid && abs(raw - g_mv) > VBAT_GLITCH_MV && abs(med - g_mv) <= VBAT_GLITCH_MV) {
        LOGV("[vbat] 本次采样 %d mV 异常（历史 %d mV），已按中值过滤\n", raw, g_mv);
    }

    g_mv = med;
    g_valid = true;
    g_percent = mv_to_percent(g_mv);

    if (g_percent != g_last_log_pct) {
        g_last_log_pct = g_percent;
        LOGV("[vbat] %d mV (%d.%02d V) -> %d%%\n",
             g_mv, g_mv / 1000, (g_mv % 1000) / 10, g_percent);
    }
}

void vbat_init(void)
{
    pinMode(VBAT_ADC_PIN, INPUT);

    analogReadResolution(12);
    analogSetPinAttenuation(VBAT_ADC_PIN, ADC_11db);

    g_inited = true;
    g_last_read_ms = 0;

    for (int i = 0; i < VBAT_HIST_N; i++) {
        if (i > 0) delay(30);
        const int seed = sample_battery_mv();
        if (seed >= 0) hist_push(seed);
    }

    vbat_update();

    const float ratio = (VBAT_R_TOP_OHM + VBAT_R_BOTTOM_OHM) / VBAT_R_BOTTOM_OHM;
    LOGI("[vbat] ADC=GPIO%d, 分压 Rtop=%.0fk/Rbottom=%.0fk (x%.2f), %s\n",
         (int)VBAT_ADC_PIN,
         VBAT_R_TOP_OHM / 1000.0f, VBAT_R_BOTTOM_OHM / 1000.0f,
         ratio,
         g_valid ? "采样正常" : "采样无效（检查引脚/分压）");
    if (g_valid) {
        LOGI("[vbat] 初始电压 %d mV (%d%%)\n", g_mv, g_percent);
    }
}

void vbat_tick(void)
{
    if (!g_inited) {
        vbat_init();
        return;
    }
    const uint32_t now = millis();
    if (now - g_last_read_ms < VBAT_READ_INTERVAL_MS) {
        return;
    }
    vbat_update();
}

int vbat_get_mv(void)
{
    return g_valid ? g_mv : -1;
}

int vbat_get_percent(void)
{
    return g_valid ? g_percent : -1;
}

bool vbat_is_valid(void)
{
    return g_valid;
}
