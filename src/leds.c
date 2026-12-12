/* ==========================================================================
 * leds.c —— RGB 三色灯（从零新写）
 *
 * 共阳极灯：PWM 占空比越高越**暗**。模式：
 *   static  固定颜色
 *   breath  亮度呼吸（三角波近似正弦，不用浮点）
 *   rainbow 色相循环
 *   blink   明暗闪烁
 *   off     关闭
 * 亮度上限 LED_MAX_PCT=45%（灯贴着屏幕，太亮会让屏幕出残影）
 * ========================================================================== */
#include "leds.h"
#include "config.h"

#include <stdio.h>

#include "Arduino.h"
#include <string.h>

#include "esp_timer.h"

static int s_r = 0, s_g = 0, s_b = 0;       /* 0~255 */
static int s_bright = 100;                  /* 0~100 */
static char s_mode[12] = "static";
static int64_t s_t0 = 0;

static int pwm_pct(int value, int scale_pct)
{
    /* value 0~255 → 灯的 PWM 占空比（8 位量程 0~255）。
       共阳极：占空比越低越亮。
       ★ 之前这里返回 0~100，而 ledcWrite 是 8 位（0~255），
         结果灯的变化范围只有 100/255≈39%，怎么调都几乎不动 —— 就是“RGB废了”。 */
    int pct = value * scale_pct / 255;
    if (pct > LED_MAX_PCT) {
        pct = LED_MAX_PCT;
    }
    return (100 - pct) * 255 / 100;          /* 反相 + 8 位量程 */
}

static void apply(int r, int g, int b, int bright)
{
    int out_r = pwm_pct(r, bright);
    int out_g = pwm_pct(g, bright);
    int out_b = pwm_pct(b, bright);
    ledcWrite(0, out_r);
    ledcWrite(1, out_g);
    ledcWrite(2, out_b);
}

void leds_init(void)
{
    ledcSetup(0, LED_PWM_HZ, 8);
    ledcSetup(1, LED_PWM_HZ, 8);
    ledcSetup(2, LED_PWM_HZ, 8);
    ledcAttachPin(PIN_LED_R, 0);
    ledcAttachPin(PIN_LED_G, 1);
    ledcAttachPin(PIN_LED_B, 2);
    apply(0, 0, 0, 100);
    s_t0 = esp_timer_get_time() / 1000;
    printf("RGB 灯就绪：共阳极反相 PWM，最大亮度 %d%%\n", LED_MAX_PCT);
}

void leds_set(int r, int g, int b, int bright, const char *mode)
{
    s_r = r;
    s_g = g;
    s_b = b;
    if (bright < 0) { bright = 0; }
    if (bright > 100) { bright = 100; }
    s_bright = bright;
    snprintf(s_mode, sizeof(s_mode), "%s",
             (mode && *mode) ? mode : "static");
    printf("灯：r=%d g=%d b=%d 亮度=%d%% 模式=%s\n", r, g, b, bright, s_mode);
    if (strcmp(s_mode, "off") == 0) {
        apply(0, 0, 0, 100);                 /* 关闭模式真的关灯 */
    } else {
        apply(s_r, s_g, s_b, s_bright);
    }
}

static void hue_to_rgb(int hue, int *r, int *g, int *b)
{
    /* hue 0~359 → RGB 0~255 */
    int h = (hue % 360 + 360) % 360;
    int x = 255 - abs((h % 120) * 255 / 60 - 255);
    if (h < 60) { *r = 255; *g = 0; *b = 255 - x; }
    else if (h < 120) { *r = 255; *g = x; *b = 0; }
    else if (h < 180) { *r = 255 - x; *g = 255; *b = 0; }
    else if (h < 240) { *r = 0; *g = 255; *b = x; }
    else if (h < 300) { *r = 0; *g = 255 - x; *b = 255; }
    else { *r = x; *g = 0; *b = 255; }
}

void leds_off(void)
{
    snprintf(s_mode, sizeof(s_mode), "off");
    apply(0, 0, 0, 100);
}

void leds_animate(void)
{
    if (strcmp(s_mode, "breath") == 0) {
        int64_t ms = esp_timer_get_time() / 1000;
        int t = (int)((ms - s_t0) % 3000);            /* 3 秒一个呼吸 */
        /* 三角波近似正弦，省去浮点 */
        int v;
        if (t < 1500) {
            v = t * 100 / 1500;
        } else {
            v = (3000 - t) * 100 / 1500;
        }
        int bright = s_bright * (20 + v * 80 / 100) / 100;
        apply(s_r, s_g, s_b, bright);
    } else if (strcmp(s_mode, "rainbow") == 0) {
        int64_t ms = esp_timer_get_time() / 1000;
        int hue = (int)((ms - s_t0) / 5 % 360);       /* 1.8 秒转一圈 */
        int r, g, b;
        hue_to_rgb(hue, &r, &g, &b);
        apply(r, g, b, s_bright);
    } else if (strcmp(s_mode, "blink") == 0) {
        int64_t ms = esp_timer_get_time() / 1000;
        int on = (int)(((ms - s_t0) / 400) % 2);      /* 每 400ms 翻转 */
        apply(on ? s_r : 0, on ? s_g : 0, on ? s_b : 0, s_bright);
    }
    /* static / off：leds_set 时已定，不用动 */
}
