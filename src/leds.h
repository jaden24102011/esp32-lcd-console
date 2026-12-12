/* ==========================================================================
 * leds.h —— RGB 三色灯（共阳极 + PWM）
 * ========================================================================== */
#ifndef FW_LEDS_H
#define FW_LEDS_H

#ifdef __cplusplus
extern "C" {
#endif
void leds_init(void);

/* 设置颜色和模式。r/g/b: 0~255；bright: 0~100；mode 见下 */
void leds_set(int r, int g, int b, int bright, const char *mode);

/* 主循环调用：呼吸/彩虹/闪烁动画推进 */
void leds_animate(void);
void leds_off(void);       /* 直接关灯（黑屏时用） */

#ifdef __cplusplus
}
#endif

#endif /* FW_LEDS_H */
