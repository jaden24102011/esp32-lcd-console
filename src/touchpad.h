/* ==========================================================================
 * touchpad.h —— 触摸（XPT2046）
 *
 * ★ 设计要点（修掉“自动翻页”和“校准点不响应”两个老问题）：
 *   - 判断“按没按”用 PENIRQ 硬件引脚（按下=低电平），
 *     不再用 ADC 阈值 —— 噪声永远不会误触发翻页；
 *   - 坐标取 0x90/0xD0 两通道（原版 MicroPython 的读法），
 *     左半边=上一页、右半边=下一页；
 *   - 没有校准流程 —— 判断按下走硬件、判断左右只看实测阈值。
 * ========================================================================== */
#ifndef FW_TOUCHPAD_H
#define FW_TOUCHPAD_H

#ifdef __cplusplus
extern "C" {
#endif
void touchpad_init(void);

/* PENIRQ 引脚原始状态：0=按下 */
int  touch_penirq(void);

/* 读一次坐标（0x90=x, 0xD0=y，连读 8 次间隔 5ms 取平均） */
void touch_sample(int *x, int *y);

int  touch_last_x(void);
int  touch_last_y(void);

/* 主循环调用：检测“按下→松开”的点击并翻页 */
void touch_poll_paging(void);

/* 点位调试：屏幕上依次出现 5 个点，逐个采按压时的原始读数。
   state: -1=没开  0~4=等第 N 点  5=完成 */
void touch_debug_start(void);
void touch_debug_poll(void);
int  touch_debug_state(void);
void touch_debug_get(int i, int *x, int *y);   /* 取第 i 个点的读数 */

#ifdef __cplusplus
}
#endif

#endif /* FW_TOUCHPAD_H */
