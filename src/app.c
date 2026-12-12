/* ==========================================================================
 * app.c —— 开机初始化与主循环（全部从零新写）
 *
 * 主循环只做 4 件事：
 *   ① 喂看门狗
 *   ② 轮询 HTTP（处理后台的请求，不阻塞）
 *   ③ 轮询触摸：检测“按下→松开”的点击，左半边=上一页、右半边=下一页
 *   ④ 推进动画（跑马灯滚动 / RGB 呼吸彩虹）
 * ========================================================================== */
#include "app.h"
#include "config.h"
#include "display.h"
#include "touchpad.h"
#include "leds.h"
#include "wifinet.h"
#include "httpsrv.h"
#include "api.h"
#include "pages.h"
#include "sdcard.h"

#include <stdio.h>
#include <string.h>

#include "Arduino.h"
#include "esp_timer.h"
#include "esp_task_wdt.h"
#include "esp_system.h"
#include "esp_sleep.h"

/* 全局开机时刻（毫秒），/api/status 报 uptime 用 */
int64_t g_boot_ms = 0;
int64_t g_last_touch_ms = 0;   /* 上次触摸时刻 */
int g_standby = 0;             /* 1=待机中 */

/* ------- 大肥鱼 RLE 开机动画（240x240 素材，2 倍最近邻，12fps） -------
   /sd/fish/fish_rle.bin   24 帧连续 RLE（每帧 14400 像素，{count,index} 对）
   /sd/fish/frame_off.bin  24 个 u32 小端：每帧在 RLE 流里的起始偏移
   /sd/fish/palette565.bin 64 个 u16 大端调色板
   ★ 无 PSRAM：不整帧解码，RLE 边解边逐行推屏（RLE 缓冲 8KB，单行缓冲 480B）。 */
#define FISH_LW      120
#define FISH_LH      120
#define FISH_NFRAMES 24
#define FISH_YOFF    ((LCD_H - 240) / 2)
#define FISH_FPS_MS  70            /* 目标帧间隔：70ms 补差后≈83ms 实际 = 12fps */

static int fish_play(int loops)
{
    static uint8_t  pal_b[128];
    static uint16_t pal[64];
    static uint32_t off[FISH_NFRAMES];
    static uint8_t  rle[8192];
    static uint8_t  row_be[LCD_W * 2];

    FILE *fp = fopen("/sd/fish/palette565.bin", "rb");
    if (fp == NULL || fread(pal_b, 1, sizeof(pal_b), fp) != sizeof(pal_b)) {
        if (fp) {
            fclose(fp);
        }
        return 0;
    }
    fclose(fp);
    for (int i = 0; i < 64; i++) {
        pal[i] = (uint16_t)((pal_b[i * 2] << 8) | pal_b[i * 2 + 1]);
    }

    fp = fopen("/sd/fish/frame_off.bin", "rb");
    if (fp == NULL || fread(off, 4, FISH_NFRAMES, fp) != FISH_NFRAMES) {
        if (fp) {
            fclose(fp);
        }
        return 0;
    }
    fclose(fp);

    FILE *f = fopen("/sd/fish/fish_rle.bin", "rb");
    if (f == NULL) {
        return 0;
    }
    fseek(f, 0, SEEK_END);
    uint32_t total = (uint32_t)ftell(f);
    uint32_t fstart[FISH_NFRAMES + 1];
    for (int i = 0; i < FISH_NFRAMES; i++) {
        fstart[i] = off[i];
    }
    fstart[FISH_NFRAMES] = total;

    disp_fill(0x0000);
    for (int loop = 0; loop < loops; loop++) {
        for (int k = 0; k < FISH_NFRAMES; k++) {
            /* 帧起点：用于结束时补差到 FISH_FPS_MS（精确 12fps） */
            int64_t frame_start = esp_timer_get_time() / 1000;
            /* ★ 触摸立即中断动画：检测到 PENIRQ 按下就停止播放 */
            if (touch_penirq() == 0) {
                fclose(f);
                printf("开机动画被触摸中断\n");
                return 2;
            }
            uint32_t seg = fstart[k + 1] - fstart[k];
            if (seg == 0 || seg > sizeof(rle)) {
                fclose(f);
                return 1;
            }
            fseek(f, (long)fstart[k], SEEK_SET);
            if (fread(rle, 1, seg, f) != seg) {
                fclose(f);
                return 1;
            }
            /* 流式 RLE：每凑满 120 个像素就推 2 行屏（整帧只设一次窗口） */
            uint32_t ri = 0;
            int run_left = 0;
            uint8_t run_val = 0;
            disp_frame_begin(0, FISH_YOFF, LCD_W, FISH_LH * 2);
            for (int y = 0; y < FISH_LH; y++) {
                for (int x = 0; x < FISH_LW; x++) {
                    if (run_left <= 0) {
                        if (ri + 1 < seg) {
                            run_left = rle[ri];
                            run_val = rle[ri + 1];
                            ri += 2;
                        } else {
                            run_left = 1;
                            run_val = 0;
                        }
                        if (run_left <= 0) {
                            run_left = 1;
                        }
                    }
                    run_left--;
                    uint16_t c = pal[run_val & 63];
                    row_be[x * 4]     = (uint8_t)(c >> 8);
                    row_be[x * 4 + 1] = (uint8_t)(c & 0xFF);
                    row_be[x * 4 + 2] = (uint8_t)(c >> 8);
                    row_be[x * 4 + 3] = (uint8_t)(c & 0xFF);
                }
                disp_frame_bytes(row_be, LCD_W * 2);
                disp_frame_bytes(row_be, LCD_W * 2);
            }
            disp_frame_end();
            esp_task_wdt_reset();
            /* ★ 精确压到 12fps：记录帧开始时间，渲染完只补差到 FISH_FPS_MS。
               渲染约 65ms，补到 83ms 正好 12fps（24帧×3轮≈6秒）。
               想调快调慢只改上面 FISH_FPS_MS 一个数。 */
            int64_t now_ms = esp_timer_get_time() / 1000;
            int64_t spent = now_ms - frame_start;
            if (spent < FISH_FPS_MS) {
                delay((int)(FISH_FPS_MS - spent));
            }
        }
    }
    fclose(f);
    return 1;
}

static void boot_splash(void)
{
    disp_fill(0x0000);

    /* ★ 优先播放 3 轮大肥鱼开机动画（存在 TF 卡上），没有就画红心 */
    if (sd_available()) {
        if (fish_play(3)) {
            printf("大肥鱼开机动画播放完毕\n");
            return;
        }
        printf("没找到 /sd/fish 动画帧，用红心开机画面\n");
    }

    /* 画一个大红心（开机标志） */
    const int cx = LCD_W / 2, cy = 120, r = 34;
    for (int y = cy - r; y <= cy + r; y++) {
        for (int x = cx - r; x <= cx + r; x++) {
            int dx = x - cx, dy = y - cy;
            if (dx * dx + dy * dy <= r * r) {
                disp_px(x, y, 0xF800);
            }
        }
    }
    /* 两个小圆补成心形顶部 */
    for (int y = cy - 28; y <= cy - 4; y++) {
        for (int x = cx - 44; x <= cx + 44; x++) {
            int d1 = (x - (cx - 17)) * (x - (cx - 17)) + (y - (cy - 17)) * (y - (cy - 17));
            int d2 = (x - (cx + 17)) * (x - (cx + 17)) + (y - (cy - 17)) * (y - (cy - 17));
            if (d1 <= 17 * 17 || d2 <= 17 * 17) {
                disp_px(x, y, 0xF800);
            }
        }
    }
    disp_text("ESP32", cx - 34, cy + 52, 0xFFFF, 0x0000, 2);
}

void app_setup(void)
{
    printf("\n\n=========== 新固件启动 ===========\n");

    g_boot_ms = esp_timer_get_time() / 1000;
    g_last_touch_ms = g_boot_ms;

    /* 开机先跑满 240MHz：点屏、挂卡、建索引都快。
       ★ 降到 80MHz 省电放在初始化完成之后（见函数末尾）。 */
    setCpuFrequencyMhz(240);

    /* 看门狗：主循环卡死超过 5 秒就自动重启 */
    esp_task_wdt_init(5, true);
    esp_task_wdt_add(NULL);

    disp_init();
    leds_init();
    touchpad_init();

    /* ★ 先挂卡，这样开机动画能从 TF 卡读大肥鱼帧 */
    sd_init();
    boot_splash();
    printf("屏幕、灯、触摸 初始化完成\n");

    /* ★ 显示书（meta 复用索引，约 1 秒就出画面），
       再连 WiFi —— 这样开机几秒就能读，不用干等 WiFi 十几秒。 */
    esp_task_wdt_reset();
    pages_init();
    esp_task_wdt_reset();
    printf("书已显示\n");

    wifi_start();
    esp_task_wdt_reset();
    http_init();
    printf("网页、接口 初始化完成\n");

    /* ★ 保持 240MHz 满频，WiFi 不掉线（优先稳定联网）。
       之前试过降 80/160MHz，WiFi 协议栈抢不到 CPU，10 秒左右必掉线。 */
}

/* ---------------- 省电三阶段 ----------------
 *   无触摸 3 分钟  → 调暗背光 + 提示“省电模式”
 *   无触摸 5 分钟  → 关背光、屏幕全黑（待机，触摸唤醒）
 *   无触摸 30 分钟 → 深度睡眠（触摸唤醒，等价于重启）
 * -------------------------------------------------- */
static int s_dimmed = 0;
static int s_was_standby = 0;

static void power_idle_tick(void)
{
    int64_t now = esp_timer_get_time() / 1000;
    int64_t idle = now - g_last_touch_ms;

    if (g_standby) {
        /* 待机中：等触摸唤醒（touchpad 检测到按压会把 g_standby 清 0） */
        s_was_standby = 1;
        return;
    }

    /* ★ 触摸已把 g_standby 清掉 = 唤醒：恢复背光 + 重画当前页。
       之前漏了这一步 —— 黑屏后触摸虽然清了标志，但背光没人开回来，
       结果“点击无法唤醒”。 */
    if (s_was_standby) {
        s_was_standby = 0;
        disp_backlight(100);
        pages_redraw();
        printf("待机唤醒：恢复背光\n");
        return;
    }

    if (idle > IDLE_DEEPSLEEP_MS) {
        printf("30 分钟无触摸，进入深度睡眠\n");
        disp_backlight(0);
        esp_sleep_enable_ext0_wakeup((gpio_num_t)PIN_TP_PENIRQ, 0);
        delay(200);
        esp_deep_sleep_start();          /* 触摸（PENIRQ 低）唤醒 = 重启 */
        return;
    }

    if (idle > IDLE_STANDBY_MS) {
        /* 第二阶段：关背光 + 关 RGB，屏幕全黑 */
        g_standby = 1;
        s_dimmed = 0;
        disp_backlight(0);
        disp_fill(0x0000);
        leds_off();
        printf("5 分钟无触摸，待机（关背光 + 关灯）\n");
        return;
    }

    if (idle > IDLE_DIM_MS && !s_dimmed) {
        /* 第一阶段：调暗背光 + 提示省电 */
        s_dimmed = 1;
        disp_backlight(50);
        disp_rect(0, DOC_AREA_H - 40, LCD_W, 40, 0x0000);
        disp_text("省电模式", (LCD_W - 4 * 8 * 2) / 2, DOC_AREA_H - 30, 0xFFE0, 0x0000, 2);
        printf("3 分钟无触摸，进入省电模式（调暗）\n");
        return;
    }

    /* 触摸后恢复 */
    if (s_dimmed && idle <= IDLE_DIM_MS) {
        s_dimmed = 0;
        disp_backlight(100);
        pages_redraw();
    }
}

void app_loop(void)
{
    static int64_t last_wdt = 0;
    int64_t now = esp_timer_get_time() / 1000;

    /* ① 喂狗 */
    if (now - last_wdt > 1000) {
        last_wdt = now;
        esp_task_wdt_reset();
    }

    /* ② HTTP（非阻塞） */
    http_poll();

    /* ②b WiFi 掉线自愈 */
    wifi_poll();

    /* ③ 触摸：点位调试优先，否则点击翻页 */
    if (touch_debug_state() >= 0 && touch_debug_state() < 5) {
        touch_debug_poll();
    } else {
        touch_poll_paging();
    }

    /* ④ 省电状态机 */
    power_idle_tick();

    /* ⑤ 动画 */
    pages_animate();
    leds_animate();

    /* 给 WiFi 和系统任务留出时间 */
    delay(10);
}
