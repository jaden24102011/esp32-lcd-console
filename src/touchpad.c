/* ==========================================================================
 * touchpad.c —— XPT2046 触摸驱动（软件 SPI bit-bang）
 *
 * 【判按下】用 PENIRQ（GPIO36）：手指一按，芯片把它拉低 —— 这是硬件给出的
 *           “按没按”信号，与 ADC 读数无关。老版本用 ADC 阈值判断，
 *           噪声和真实按压的读数重叠，导致文字自动翻页、校准乱采点。
 *           改用 PENIRQ 后噪声永远不可能触发翻页。
 *
 * 【取坐标】发 [cmd][0][0] 3 字节、同时收 3 字节（全双工 24 时钟），
 *           结果 = ((rx[1]<<8)|rx[2])>>4，时钟上升沿采样；
 *           连读 8 次、每次间隔 5ms、丢弃越界样本、取平均。
 *           0x90 = 纵向（上小下大），0xD0 = 横向（左大右小）。
 *
 * 【翻页】松开瞬间用 0xD0（横向）判左右：
 *           > 1200 → 左半边 → 上一页；< 900 → 右半边 → 下一页；
 *           中间区默认下一页；按住 ≥ 600ms 算长按 → 左退 5 页 / 右进 5 页；
 *           两次翻页至少间隔 400ms；开机头 2 秒不响应；
 *           黑屏唤醒的那一次按压只唤醒、不翻页。
 *
 * 【本次整理改动】
 *   ★1 删掉重复的 #include "config.h" 和一行重复的分隔注释。
 *   ★2 头注释的“按 X 与中值 2047 比较 / 短按下一页、长按上一页”是旧逻辑，
 *      已改成与代码一致的描述（0xD0 判左右 + 长按跳 5 页）。
 *   ★3 两段几乎一样的“定时重新采样”合并为 tp_resample()。
 *   ★4 去掉 touch_sample() 里的冗余赋值和无效的 (void)x。
 * ========================================================================== */
#include "touchpad.h"
#include "config.h"
#include "pages.h"
#include "app.h"
#include "display.h"

#include <stdio.h>

#include "Arduino.h"

#include "driver/gpio.h"
#include "esp_timer.h"
#include "soc/gpio_struct.h"

/* ---------------- 引脚 ---------------- */
static inline void tp_pin(int pin, int level)
{
    if (pin < 32) {
        if (level) {
            GPIO.out_w1ts = (uint32_t)(1u << pin);
        } else {
            GPIO.out_w1tc = (uint32_t)(1u << pin);
        }
    } else {
        uint32_t m = (uint32_t)(1u << (pin - 32));
        if (level) {
            GPIO.out1_w1ts.val = m;
        } else {
            GPIO.out1_w1tc.val = m;
        }
    }
}

#define TP_SCK_HI()  tp_pin(PIN_TP_SCK, 1)
#define TP_SCK_LO()  tp_pin(PIN_TP_SCK, 0)
#define TP_MOSI_HI() tp_pin(PIN_TP_MOSI, 1)
#define TP_MOSI_LO() tp_pin(PIN_TP_MOSI, 0)
#define TP_CS_LO()   tp_pin(PIN_TP_CS, 0)
#define TP_CS_HI()   tp_pin(PIN_TP_CS, 1)

static inline int tp_miso(void)
{
    return gpio_get_level(PIN_TP_MISO) ? 1 : 0;
}

/* bit-bang 间隔。改小会开始读到脏数据（XPT2046 最高 2MHz 左右） */
static inline void tp_delay(void)
{
    for (volatile int i = 0; i < 60; i++) {
    }
}

/* ---------------- 读一个通道 ---------------- */
static int xpt_read(uint8_t cmd)
{
    const uint8_t tx[3] = { cmd, 0, 0 };
    uint8_t rx[3] = { 0, 0, 0 };

    TP_CS_LO();
    for (int b = 0; b < 3; b++) {
        uint8_t v = 0;
        for (int i = 7; i >= 0; i--) {
            if (tx[b] & (1 << i)) {
                TP_MOSI_HI();
            } else {
                TP_MOSI_LO();
            }
            tp_delay();
            TP_SCK_HI();
            tp_delay();
            if (tp_miso()) {
                v |= (uint8_t)(1 << i);
            }
            TP_SCK_LO();
            tp_delay();
        }
        rx[b] = v;
    }
    TP_CS_HI();
    tp_delay();

    return ((rx[1] << 8) | rx[2]) >> 4;
}

/* ---------------- 状态 ---------------- */
static int s_last_x = 2047;
static int s_last_y = 0;
static int s_pressed = 0;
static int64_t s_press_ms = 0;
static int64_t s_last_flip_ms = 0;
static int s_tap_ymax = 0;         /* 本次按压期间 0xD0 的最大值 */
static int s_wake_eat_tap = 0;     /* 1 = 唤醒按压，松开时吃掉不翻页 */

void touchpad_init(void)
{
    gpio_config_t out = {0};
    out.mode = GPIO_MODE_OUTPUT;
    out.pin_bit_mask = (1ULL << PIN_TP_SCK) | (1ULL << PIN_TP_MOSI) |
                       (1ULL << PIN_TP_CS);
    gpio_config(&out);

    gpio_config_t in = {0};
    in.mode = GPIO_MODE_INPUT;
    in.pin_bit_mask = (1ULL << PIN_TP_MISO) | (1ULL << PIN_TP_PENIRQ);
    in.pull_up_en = GPIO_PULLUP_ENABLE;   /* PENIRQ 平时被上拉，按下被芯片拉低 */
    gpio_config(&in);

    TP_SCK_LO();
    TP_MOSI_LO();
    TP_CS_HI();

    printf("触摸就绪：PENIRQ 判按下，0x90/0xD0 取坐标，0xD0 > 1200 为左半边\n");
}

int touch_penirq(void)
{
    return gpio_get_level(PIN_TP_PENIRQ);
}

/* 消抖：间隔 2ms 连续两次读到低电平才算按下 */
static int penirq_pressed_debounced(void)
{
    if (gpio_get_level(PIN_TP_PENIRQ) != 0) {
        return 0;
    }
    delayMicroseconds(2000);
    return gpio_get_level(PIN_TP_PENIRQ) == 0;
}

/* 用一组命令采 8 次取平均（丢弃越界样本） */
static void sample_set(uint8_t cmd_x, uint8_t cmd_y, int *ax, int *ay)
{
    int xs = 0, ys = 0, k = 0;

    for (int i = 0; i < 8; i++) {
        int rx = xpt_read(cmd_x);
        int ry = xpt_read(cmd_y);
        if (rx > 100 && rx < 4000 && ry > 100 && ry < 4000) {
            xs += rx;
            ys += ry;
            k++;
        }
        if (i < 7) {
            delay(5);
        }
    }
    if (k > 0) {
        *ax = xs / k;
        *ay = ys / k;
    } else {
        *ax = 2047;
        *ay = 0;
    }
}

void touch_sample(int *x, int *y)
{
    /* 只用单命令组（0x90/0xD0）。这块板的位置通道按压时恒 2047，
       换常供电命令也一样，所以不需要双命令尝试；按没按交给 PENIRQ。 */
    int ax, ay;
    sample_set(0x90, 0xD0, &ax, &ay);
    s_last_x = ax;
    s_last_y = ay;
    if (x != NULL) {
        *x = ax;
    }
    if (y != NULL) {
        *y = ay;
    }
}

int touch_last_x(void)
{
    return s_last_x;
}

int touch_last_y(void)
{
    return s_last_y;
}

/* ★3 定时重新采一次坐标（空闲 200ms 一次，按压期间 60ms 一次） */
static void tp_resample(int64_t now, int64_t interval_ms)
{
    static int64_t last_ms = 0;
    if (now - last_ms < interval_ms) {
        return;
    }
    last_ms = now;
    touch_sample(NULL, NULL);
    if (s_last_y > s_tap_ymax) {
        s_tap_ymax = s_last_y;
    }
}

/* ---------------- 点位调试：5 个已知位置采原始读数 ---------------- */
#define TDBG_N        5
static const int   TDBG_PX[TDBG_N] = { 40, 200, 40, 200, 120 };
static const int   TDBG_PY[TDBG_N] = { 60, 60, 260, 260, 160 };
static const char *TDBG_NAME[TDBG_N] = { "左上", "右上", "左下", "右下", "中心" };
static int s_tdbg_state = -1;      /* -1 关；0..4 等点；5 完成 */
static int s_tdbg_pressed = 0;
static int s_tdbg_x[TDBG_N], s_tdbg_y[TDBG_N];

static void tdbg_draw_target(int i)
{
    disp_fill(0x0000);
    char msg[32];
    snprintf(msg, sizeof(msg), "Tap %d/5 %s", i + 1, TDBG_NAME[i]);
    disp_text(msg, 8, 4, 0xFFFF, 0x0000, 2);

    int cx = TDBG_PX[i], cy = TDBG_PY[i];
    /* 黄色方框 + 红叉 */
    disp_rect(cx - 24, cy - 24, 49, 3, 0xFFE0);
    disp_rect(cx - 24, cy + 21, 49, 3, 0xFFE0);
    disp_rect(cx - 24, cy - 24, 3, 48, 0xFFE0);
    disp_rect(cx + 21, cy - 24, 3, 48, 0xFFE0);
    disp_rect(cx - 18, cy - 2, 37, 5, 0xF800);
    disp_rect(cx - 2, cy - 18, 5, 37, 0xF800);
}

static void tdbg_show_result(int i)
{
    char msg[48];
    snprintf(msg, sizeof(msg), "%s: X=%d Y=%d", TDBG_NAME[i],
             s_tdbg_x[i], s_tdbg_y[i]);
    disp_rect(8, LCD_H - 60, LCD_W - 16, 24, 0x0000);
    disp_text(msg, 8, LCD_H - 58, 0x07E0, 0x0000, 1);
    printf("[TDBG] %s -> X=%d Y=%d\n", TDBG_NAME[i], s_tdbg_x[i], s_tdbg_y[i]);
}

static void tdbg_show_summary(void)
{
    disp_fill(0x0000);
    disp_text("Done! Raw values:", 8, 8, 0xFFFF, 0x0000, 2);
    for (int i = 0; i < TDBG_N; i++) {
        char msg[40];
        snprintf(msg, sizeof(msg), "%s X=%d Y=%d", TDBG_NAME[i],
                 s_tdbg_x[i], s_tdbg_y[i]);
        disp_text(msg, 8, 50 + i * 40, 0xFFE0, 0x0000, 2);
    }
    disp_text("(see /api/touchdebug)", 8, LCD_H - 30, 0x8410, 0x0000, 1);
}

void touch_debug_start(void)
{
    s_tdbg_state = 0;
    s_tdbg_pressed = 0;
    tdbg_draw_target(0);
    printf("[TDBG] 点位调试开始：依次按屏幕上的 5 个点\n");
}

void touch_debug_poll(void)
{
    if (s_tdbg_state < 0 || s_tdbg_state >= TDBG_N) {
        return;
    }
    int pressed = penirq_pressed_debounced();

    if (pressed && !s_tdbg_pressed) {
        s_tdbg_pressed = 1;
        touch_sample(&s_tdbg_x[s_tdbg_state], &s_tdbg_y[s_tdbg_state]);
        tdbg_show_result(s_tdbg_state);
    } else if (!pressed && s_tdbg_pressed) {
        s_tdbg_pressed = 0;
        s_tdbg_state++;
        if (s_tdbg_state >= TDBG_N) {
            tdbg_show_summary();
        } else {
            tdbg_draw_target(s_tdbg_state);
        }
    }
}

int touch_debug_state(void)
{
    return s_tdbg_state;
}

void touch_debug_get(int i, int *x, int *y)
{
    if (i < 0 || i >= TDBG_N || x == NULL || y == NULL) {
        if (x != NULL) {
            *x = 0;
        }
        if (y != NULL) {
            *y = 0;
        }
        return;
    }
    *x = s_tdbg_x[i];
    *y = s_tdbg_y[i];
}

/* ---------------- 点击翻页 ---------------- */
void touch_poll_paging(void)
{
    int64_t now = esp_timer_get_time() / 1000;

    /* 开机后 2 秒内忽略触摸：
       深度睡眠是“摸一下唤醒 = 重启”，唤醒的那根手指还按在屏上，
       开机后若立刻当成按压，按住超过 0.6 秒就会被判成长按 → 跳 5 页。 */
    if (now - g_boot_ms < 2000) {
        return;
    }

    int pressed = penirq_pressed_debounced();

    if (pressed && !s_pressed) {
        /* 刚按下：立刻采一次坐标 */
        s_pressed = 1;
        s_press_ms = now;
        s_tap_ymax = 0;
        g_last_touch_ms = now;            /* 记录活动（省电计时用） */

        /* 黑屏唤醒时：本次按压只负责唤醒，松开时绝不翻页 */
        if (g_standby) {
            s_wake_eat_tap = 1;
        }
        g_standby = 0;
        touch_sample(NULL, NULL);
        s_tap_ymax = s_last_y;
    } else if (pressed) {
        /* 按着不动：每 60ms 再采一次 —— 用按压期间最后一次读数判方向。
           刚接触时接触电阻还没稳，读数可能还是中值；按实了才准。 */
        tp_resample(now, 60);
    } else if (s_pressed) {
        /* 刚松开：算一次点击 */
        s_pressed = 0;

        /* 黑屏唤醒的这次按压：松开时只清标志，绝不翻页 */
        if (s_wake_eat_tap) {
            s_wake_eat_tap = 0;
            printf("[WAKE] 唤醒按压已吃掉，不翻页\n");
            return;
        }

        int64_t dur = now - s_press_ms;
        if (dur > 30 && dur < 2500 && now - s_last_flip_ms > 400) {
            s_last_flip_ms = now;

            /* 左/右判据（5 点实测）：0xD0 通道左≈1629、右≈439，左高右低。
               优先用“按实后的最后一次读数”；轻按时读数会回到中值，
               再用“按压期间的峰值”补判。 */
            int y = s_last_y;
            int left = (y > 1200) || (s_tap_ymax > 1100);
            printf("[TAP] x=%d y=%d ymax=%d dur=%lldms\n",
                   s_last_x, y, s_tap_ymax, (long long)dur);

            if (dur >= 600) {
                /* 长按：方向跟随按压位置 —— 左边后退 5 页，右边前进 5 页 */
                if (left) {
                    pages_jump(-5);
                    printf("  → 长按左边，后退 5 页\n");
                } else {
                    pages_jump(5);
                    printf("  → 长按右边，前进 5 页\n");
                }
            } else if (left) {
                pages_prev();
                printf("  → 左半边，上一页\n");
            } else {
                pages_next();
                printf("  → 右半边，下一页\n");
            }
        }
    }
}
