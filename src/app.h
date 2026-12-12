/* ==========================================================================
 * app.h —— 程序骨架：初始化与主循环
 * ========================================================================== */
#ifndef FW_APP_H
#define FW_APP_H

#ifdef __cplusplus
extern "C" {
#endif
#include <stdint.h>

/* 开机时刻（毫秒），api.c 报 uptime 用 */
extern int64_t g_boot_ms;

/* 上次触摸时刻（毫秒）—— touchpad 在有按压时更新，app 用来算“无触摸多久” */
extern int64_t g_last_touch_ms;

/* 1 = 待机中（背光关、屏幕黑），触摸唤醒 */
extern int g_standby;

void app_setup(void);
void app_loop(void);

#ifdef __cplusplus
}
#endif

#endif /* FW_APP_H */
