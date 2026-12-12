/* ==========================================================================
 * config.h —— 全部硬件事实（引脚、尺寸、账号），新固件唯一配置点
 *
 *   LCDWiki E32R28T：ESP32 + 2.8" ILI9341 (240x320) + XPT2046 电阻触摸
 * ========================================================================== */
#ifndef FW_CONFIG_H
#define FW_CONFIG_H

#ifdef __cplusplus
extern "C" {
#endif
/* ---------- 屏幕 ---------- */
#define LCD_W            240
#define LCD_H            320
#define PIN_LCD_SCK      14
#define PIN_LCD_MOSI     13
#define PIN_LCD_CS       15
#define PIN_LCD_DC       2
#define PIN_LCD_BL       21      /* 背光：高电平亮 */

/* ---------- 触摸（XPT2046，独立 SPI 引脚组） ---------- */
#define PIN_TP_SCK       25
#define PIN_TP_MOSI      32
#define PIN_TP_MISO      39
#define PIN_TP_CS        33
#define PIN_TP_PENIRQ    36      /* ★ 按下时变低：这是判按下的硬件信号 */

/* ---------- RGB 灯（共阳极：占空比越低越亮） ---------- */
#define PIN_LED_R        22
#define PIN_LED_G        16
#define PIN_LED_B        17
#define LED_PWM_HZ       8000
#define LED_MAX_PCT      45

/* ---------- 网络 ---------- */
#define WIFI_JSON_PATH   "/littlefs/wifi.json"
#define AP_SSID          "ESP32-Setup"
#define AP_PASS          "12345678"
#define HTTP_PORT        80

/* ---------- 认证 ----------
   真实账号密码放在 src/secrets.h（已被 .gitignore 排除，不入库）。
   抄一份 src/secrets.h.example 改成 secrets.h 即可；没有该文件时退回下面
   的默认值，照样能编译，只是后台账号变成 admin / change-me。 */
#if defined(__has_include)
#  if __has_include("secrets.h")
#    include "secrets.h"
#  endif
#endif
#ifndef AUTH_USER
#define AUTH_USER        "admin"
#endif
#ifndef AUTH_PASS
#define AUTH_PASS        "change-me"
#endif

/* ---------- 文件 ---------- */
#define PAGE_HTML_PATH   "/littlefs/page.html"
#define FONT16_PATH   "/littlefs/font16.bin"

/* ---------- 中文字库 ---------- */
#define FONT_LO          0x4E00      /* CJK 统一汉字起始码点 */
#define FONT_HI          0x9FA5      /* 结束码点 */
#define FONT_GLYPH_W     20
#define FONT_GLYPH_H     20
#define FONT_GLYPH_BYTES 60          /* 20 行 x 每行 3 字节 */
#define GLYPH_ROW_BYTES  ((FONT_GLYPH_W + 7) / 8)
#define FONT24_PATH      "/sd/font20.bin"
#define PUNCT24_PATH     "/sd/punct20.bin"   /* 标点字库 */

/* ---------- 文字分页 ---------- */
#define PAGE_TEXT_MAX    6000        /* 最多 6000 字（中文 JSON 18KB，缓冲 20KB）*/

/* ---------- TF 卡（MicroSD，SPI 模式） ---------- */
#define PIN_SD_CS        5
#define PIN_SD_SCK       18
#define PIN_SD_MOSI      23
#define PIN_SD_MISO      19
#define SD_TEXT_PATH     "/sd/text.txt"   /* 文字存到 TF 卡：不限量 + 断电不丢 */
#define SD_IDX_PATH      "/sd/text.idx"   /* 分页索引：每页起始字节偏移 x 4 字节 */
#define SD_CURPAGE_PATH  "/sd/curpage.txt" /* 上次读到的页码（开机恢复） */
#define SD_META_PATH     "/sd/text.meta"  /* 索引校验信息（开机复用索引，免重扫） */
#define DOC_AREA_W       240
#define DOC_AREA_H       300

/* ---------- 电脑开关机（新页面把 IP/MAC 作为参数传过来，这里只是默认值） ---------- */
#ifndef PC_AGENT_TOKEN
#define PC_AGENT_TOKEN   "change-me-too"
#endif
#define PC_SHUTDOWN_DELAY 20

/* ---------- 省电（无触摸自动降功耗） ---------- */
#define IDLE_DIM_MS        (3L * 60 * 1000)   /* 3 分钟：调暗背光，提示省电 */
#define IDLE_STANDBY_MS    (5L * 60 * 1000)   /* 5 分钟：关背光，屏幕全黑 */
#define IDLE_DEEPSLEEP_MS  (30L * 60 * 1000)  /* 30 分钟：深度睡眠，触摸唤醒 */

#ifdef __cplusplus
}
#endif

#endif /* FW_CONFIG_H */
