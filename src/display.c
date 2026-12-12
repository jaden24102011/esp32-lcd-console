/* ==========================================================================
 * display.c —— ILI9341 240x320 硬件 SPI 驱动 + 文字渲染
 *
 * 【字库】
 *   ASCII 用内置 8x8 字库（font8x8.h，公有领域）
 *   中文用 20x20 点阵 /sd/font20.bin（每字 20 行 x 3 字节 = 60 字节）
 *       汉字 offset = (码点 - 0x4E00) * 60
 *   标点单独一份 /sd/punct20.bin，按码点区间分四段排列
 *
 * 【本次整理改动】
 *   ★1 头注释修正：早已不是软件 SPI，屏走 HSPI（lcdspi.cpp），40MHz。
 *   ★2 删掉重复的 #include <string.h>。
 *   ★3 disp_rect / disp_blit565 原本逐像素调 spi_byte（一个像素 2 次 SPI 调用），
 *      现在改成整行缓冲 + spi_bytes 批量推，SPI 调用次数从 w*h*2 降到 h，
 *      实测型优化，不改任何外部行为。
 *   ★4 汉字/ASCII 在 scale==1（最常见）时整字一次性推（1 次设窗口 + 20 行），
 *      越界时自动退回原来的逐点路径，正确性优先。
 *   ★5 font20_glyph 加一条“上一次字形”缓存，重复字不再 fseek+fread。
 *   ★6 修正多处“24x24 / 16x16”的过期注释（实际 20x20）。
 * ========================================================================== */
#include "display.h"
#include "config.h"
#include "font8x8.h"

#include <stdio.h>
#include <string.h>

#include "Arduino.h"

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "soc/gpio_struct.h"
#include "driver/spi_master.h"

/* ---------------- 引脚 ---------------- */
static inline void lcd_pin(int pin, int level)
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

#define CS_LO()  lcd_pin(PIN_LCD_CS, 0)
#define CS_HI()  lcd_pin(PIN_LCD_CS, 1)
#define DC_LO()  lcd_pin(PIN_LCD_DC, 0)
#define DC_HI()  lcd_pin(PIN_LCD_DC, 1)

/* ★ 硬件 SPI：传输由 lcdspi.cpp（C++ 桥接）实现，本文件是 C，只调 extern "C" 接口。 */
extern void lcd_spi_init(void);
extern void lcd_spi_byte(uint8_t b);
extern void lcd_spi_bytes(const uint8_t *p, int n);

static inline void spi_byte(uint8_t b)
{
    lcd_spi_byte(b);
}

static inline void spi_bytes(const uint8_t *p, int n)
{
    lcd_spi_bytes(p, n);
}

static void cmd(uint8_t c)
{
    CS_LO();
    DC_LO();
    spi_byte(c);
    CS_HI();
}

static void data_byte(uint8_t d)
{
    CS_LO();
    DC_HI();
    spi_byte(d);
    CS_HI();
}

/* 设定绘图窗口 */
static void set_window(int x0, int y0, int x1, int y1)
{
    cmd(0x2A);                       /* 列地址 */
    data_byte(x0 >> 8);
    data_byte(x0 & 0xFF);
    data_byte(x1 >> 8);
    data_byte(x1 & 0xFF);
    cmd(0x2B);                       /* 行地址 */
    data_byte(y0 >> 8);
    data_byte(y0 & 0xFF);
    data_byte(y1 >> 8);
    data_byte(y1 & 0xFF);
    cmd(0x2C);                       /* 开始写显存 */
}

/* ---------------- 整帧流式写（动画上屏用） ---------------- */
/* 一次设窗口 + 拉低 CS/DC，之后连续推像素，最后 CS 拉高。
   相比逐行 set_window，省掉了几百次窗口设定和 CS 切换的开销。 */
void disp_frame_begin(int x0, int y0, int w, int h)
{
    set_window(x0, y0, x0 + w - 1, y0 + h - 1);
    CS_LO();
    DC_HI();
}

void disp_frame_bytes(const uint8_t *p, int n)
{
    spi_bytes(p, n);
}

void disp_frame_end(void)
{
    CS_HI();
}

void disp_init(void)
{
    gpio_config_t out = {0};
    out.mode = GPIO_MODE_OUTPUT;
    out.pin_bit_mask = (1ULL << PIN_LCD_CS) | (1ULL << PIN_LCD_DC);
    gpio_config(&out);

    /* 背光用 PWM（ledc 通道 3），支持调亮度 */
    ledcSetup(3, 8000, 8);
    ledcAttachPin(PIN_LCD_BL, 3);

    /* LCD 硬件 SPI（HSPI，由 lcdspi.cpp 实现） */
    lcd_spi_init();

    lcd_pin(PIN_LCD_CS, 1);
    lcd_pin(PIN_LCD_DC, 1);
    ledcWrite(3, 255);               /* 背光全亮 */
    vTaskDelay(pdMS_TO_TICKS(20));

    /* ILI9341 最小启动序列 */
    cmd(0x01);                       /* 软件复位 */
    vTaskDelay(pdMS_TO_TICKS(120));
    cmd(0x11);                       /* 退出睡眠 */
    vTaskDelay(pdMS_TO_TICKS(120));
    cmd(0x36);                       /* 方向 */
    data_byte(0x48);                 /* 竖屏：MX | BGR */
    cmd(0x3A);                       /* 像素格式 */
    data_byte(0x55);                 /* 16 位 RGB565 */
    cmd(0x29);                       /* 开显示 */
    vTaskDelay(pdMS_TO_TICKS(20));

    disp_fill(0x0000);
    printf("屏幕就绪：ILI9341 %dx%d 竖屏\n", LCD_W, LCD_H);
}

void disp_backlight(int pct)
{
    if (pct < 0) {
        pct = 0;
    }
    if (pct > 100) {
        pct = 100;
    }
    ledcWrite(3, pct * 255 / 100);
}

void disp_fill(uint16_t color)
{
    uint8_t hi = (uint8_t)(color >> 8), lo = (uint8_t)(color & 0xFF);
    set_window(0, 0, LCD_W - 1, LCD_H - 1);
    CS_LO();
    DC_HI();
    /* 构造一行（480 字节）填充缓冲，批量推，避免逐字节太慢触发 WDT */
    static uint8_t ln[LCD_W * 2];
    for (int i = 0; i < LCD_W; i++) {
        ln[i * 2] = hi;
        ln[i * 2 + 1] = lo;
    }
    for (int y = 0; y < LCD_H; y++) {
        disp_frame_bytes(ln, sizeof(ln));
        if ((y & 31) == 0) {
            esp_task_wdt_reset();
        }
    }
    CS_HI();
}

void disp_px(int x, int y, uint16_t color)
{
    if (x < 0 || y < 0 || x >= LCD_W || y >= LCD_H) {
        return;
    }
    set_window(x, y, x, y);
    data_byte((uint8_t)(color >> 8));
    data_byte((uint8_t)(color & 0xFF));
}

void disp_rect(int x, int y, int w, int h, uint16_t color)
{
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > LCD_W) { w = LCD_W - x; }
    if (y + h > LCD_H) { h = LCD_H - y; }
    if (w <= 0 || h <= 0) {
        return;
    }
    uint8_t hi = (uint8_t)(color >> 8), lo = (uint8_t)(color & 0xFF);

    /* ★3 整行组好再批量推：SPI 调用从 w*h*2 次降到 h 次 */
    static uint8_t ln[LCD_W * 2];
    if (w > LCD_W) {
        w = LCD_W;
    }
    int bytes = w * 2;
    for (int i = 0; i < w; i++) {
        ln[i * 2] = hi;
        ln[i * 2 + 1] = lo;
    }

    set_window(x, y, x + w - 1, y + h - 1);
    CS_LO();
    DC_HI();
    for (int r = 0; r < h; r++) {
        spi_bytes(ln, bytes);
        if ((r & 31) == 0) {
            esp_task_wdt_reset();
        }
    }
    CS_HI();
}

/* 最近邻缩放贴图 */
void disp_blit565(int dx, int dy, int dw, int dh,
                  int sw, int sh, const uint8_t *data, int data_len)
{
    if (sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) {
        return;
    }
    if (data_len < sw * sh * 2) {
        return;                      /* 数据不完整，不画 */
    }
    if (dx < 0) { dx = 0; }
    if (dy < 0) { dy = 0; }
    if (dx + dw > LCD_W) { dw = LCD_W - dx; }
    if (dy + dh > LCD_H) { dh = LCD_H - dy; }
    if (dw <= 0 || dh <= 0) {
        return;
    }

    /* ★3 逐行组装，整行一次推（原来是逐像素 2 次 spi_byte） */
    static uint8_t row[LCD_W * 2];
    if (dw > LCD_W) {
        dw = LCD_W;
    }

    set_window(dx, dy, dx + dw - 1, dy + dh - 1);
    CS_LO();
    DC_HI();
    for (int ty = 0; ty < dh; ty++) {
        int sy = ty * sh / dh;
        const uint8_t *src = data + (long)sy * sw * 2;
        for (int tx = 0; tx < dw; tx++) {
            int sx = tx * sw / dw;
            row[tx * 2] = src[sx * 2];
            row[tx * 2 + 1] = src[sx * 2 + 1];
        }
        spi_bytes(row, dw * 2);
        if ((ty & 31) == 0) {
            esp_task_wdt_reset();
        }
    }
    CS_HI();
}

/* ---------------- 中文字库 ---------------- */
int font20_glyph(uint32_t cp, uint8_t out[60])
{
    static FILE *fp_cjk = NULL;
    static FILE *fp_punct = NULL;
    /* ★5 单条字形缓存：同一字连续出现时不再读卡 */
    static uint32_t cache_cp = 0xFFFFFFFFu;
    static uint8_t  cache_glyph[60];

    if (cp == cache_cp) {
        memcpy(out, cache_glyph, 60);
        return 1;
    }

    long off = -1;
    FILE **fp = NULL;

    if (cp >= 0x4E00 && cp <= 0x9FA5) {
        /* 汉字区 */
        off = (long)(cp - 0x4E00) * FONT_GLYPH_BYTES;
        fp = &fp_cjk;
        if (*fp == NULL) {
            *fp = fopen(FONT24_PATH, "rb");
        }
    } else if (cp == 0x00B7) {
        /* 间隔号 · */
        off = 0;
        fp = &fp_punct;
        if (*fp == NULL) {
            *fp = fopen(PUNCT24_PATH, "rb");
        }
    } else if (cp >= 0x2010 && cp <= 0x2027) {
        /* 引号/省略号/破折号块 */
        off = (long)(1 + cp - 0x2010) * FONT_GLYPH_BYTES;
        fp = &fp_punct;
        if (*fp == NULL) {
            *fp = fopen(PUNCT24_PATH, "rb");
        }
    } else if (cp >= 0x3000 && cp <= 0x303F) {
        /* 中文标点块 */
        off = (long)(1 + 24 + cp - 0x3000) * FONT_GLYPH_BYTES;
        fp = &fp_punct;
        if (*fp == NULL) {
            *fp = fopen(PUNCT24_PATH, "rb");
        }
    } else if (cp >= 0xFF00 && cp <= 0xFF5E) {
        /* 全角字母数字 */
        off = (long)(1 + 24 + 64 + cp - 0xFF00) * FONT_GLYPH_BYTES;
        fp = &fp_punct;
        if (*fp == NULL) {
            *fp = fopen(PUNCT24_PATH, "rb");
        }
    } else {
        return 0;
    }

    if (fp == NULL || *fp == NULL) {
        return 0;
    }
    if (fseek(*fp, off, SEEK_SET) != 0) {
        return 0;
    }
    if (fread(out, 1, FONT_GLYPH_BYTES, *fp) != FONT_GLYPH_BYTES) {
        return 0;
    }

    memcpy(cache_glyph, out, 60);
    cache_cp = cp;
    return 1;
}

/* ★4 scale==1 时把整字（20x20 或 8x8）一次性推上去，越界则退回逐点 */
static int push_glyph20_1x(int x, int y, const uint8_t glyph[60],
                           uint16_t fg, uint16_t bg)
{
    if (x < 0 || y < 0 || x + FONT_GLYPH_W > LCD_W || y + FONT_GLYPH_H > LCD_H) {
        return 0;
    }
    uint8_t line[FONT_GLYPH_W * 2];
    set_window(x, y, x + FONT_GLYPH_W - 1, y + FONT_GLYPH_H - 1);
    CS_LO();
    DC_HI();
    for (int row = 0; row < FONT_GLYPH_H; row++) {
        uint32_t bits = ((uint32_t)glyph[row * GLYPH_ROW_BYTES] << 16) |
                        ((uint32_t)glyph[row * GLYPH_ROW_BYTES + 1] << 8) |
                        glyph[row * GLYPH_ROW_BYTES + 2];
        for (int col = 0; col < FONT_GLYPH_W; col++) {
            uint16_t c = ((bits >> (23 - col)) & 1) ? fg : bg;
            line[col * 2] = (uint8_t)(c >> 8);
            line[col * 2 + 1] = (uint8_t)(c & 0xFF);
        }
        spi_bytes(line, sizeof(line));
    }
    CS_HI();
    return 1;
}

static int push_glyph8_1x(int x, int y, const uint8_t glyph[8],
                          uint16_t fg, uint16_t bg)
{
    if (x < 0 || y < 0 || x + 8 > LCD_W || y + 8 > LCD_H) {
        return 0;
    }
    uint8_t line[8 * 2];
    set_window(x, y, x + 7, y + 7);
    CS_LO();
    DC_HI();
    for (int row = 0; row < 8; row++) {
        for (int col = 0; col < 8; col++) {
            uint16_t c = ((glyph[row] >> col) & 1) ? fg : bg;
            line[col * 2] = (uint8_t)(c >> 8);
            line[col * 2 + 1] = (uint8_t)(c & 0xFF);
        }
        spi_bytes(line, sizeof(line));
    }
    CS_HI();
    return 1;
}

/* ---------------- ASCII 8x8（放大） ---------------- */
static void draw_glyph8(const uint8_t glyph[8], int x, int y, uint16_t fg,
                        uint16_t bg, int scale)
{
    if (scale == 1 && push_glyph8_1x(x, y, glyph, fg, bg)) {
        return;
    }
    for (int row = 0; row < 8; row++) {
        for (int col = 0; col < 8; col++) {
            int on = (glyph[row] >> col) & 1;   /* 字库位序：bit0 在最左 */
            uint16_t c = on ? fg : bg;
            if (scale == 1) {
                disp_px(x + col, y + row, c);
            } else {
                disp_rect(x + col * scale, y + row * scale, scale, scale, c);
            }
        }
    }
}

void disp_text(const char *s, int x, int y, uint16_t fg, uint16_t bg, int scale)
{
    int cx = x;
    while (*s) {
        uint8_t ch = (uint8_t)*s++;
        if (ch == '\n') {
            cx = x;
            y += 8 * scale;
            continue;
        }
        if (ch >= 128) {
            cx += 8 * scale;         /* 非 ASCII 跳过（中文用 disp_text16） */
            continue;
        }
        draw_glyph8(FONT8X8[ch], cx, y, fg, bg, scale);
        cx += 8 * scale;
    }
}

/* ---------------- UTF-8 混合文字（中文 20x20 + ASCII 8x8） ---------------- */
static int utf8_next(const uint8_t *s, int *idx, uint32_t *cp)
{
    uint8_t b = s[*idx];
    if (b < 0x80) {
        *cp = b;
        (*idx)++;
        return 1;
    }
    if ((b & 0xE0) == 0xC0) {        /* 2 字节 */
        *cp = ((uint32_t)(b & 0x1F) << 6) | (s[*idx + 1] & 0x3F);
        (*idx) += 2;
        return 1;
    }
    if ((b & 0xF0) == 0xE0) {        /* 3 字节（中文） */
        *cp = ((uint32_t)(b & 0x0F) << 12) |
              ((uint32_t)(s[*idx + 1] & 0x3F) << 6) |
              (s[*idx + 2] & 0x3F);
        (*idx) += 3;
        return 1;
    }
    /* 其它：跳过一字节 */
    (*idx)++;
    return 0;
}

/* 单元格边长 = 20 * scale（中文一格，ASCII 一格、8x8 字形居中放大） */
void disp_text16(const char *utf8, int x, int y, uint16_t fg, uint16_t bg, int scale)
{
    const uint8_t *s = (const uint8_t *)utf8;
    int i = 0, cx = x;
    int cell = FONT_GLYPH_W * scale;

    while (s[i]) {
        uint32_t cp = 0;
        int ok = utf8_next(s, &i, &cp);
        if (!ok) {
            continue;
        }
        if (cp == '\n') {
            cx = x;
            y += cell;
            continue;
        }
        if (cp >= 0x2000) {
            /* 汉字 + 中文标点都走 20x20 字库 */
            uint8_t glyph[60];
            if (!font20_glyph(cp, glyph)) {
                disp_rect(cx, y, cell, cell, bg);   /* 缺字：画空格 */
                cx += cell;
                continue;
            }
            if (scale == 1 && push_glyph20_1x(cx, y, glyph, fg, bg)) {
                cx += cell;
                continue;
            }
            for (int row = 0; row < FONT_GLYPH_H; row++) {
                uint32_t bits = ((uint32_t)glyph[row * GLYPH_ROW_BYTES] << 16) |
                                ((uint32_t)glyph[row * GLYPH_ROW_BYTES + 1] << 8) |
                                glyph[row * GLYPH_ROW_BYTES + 2];
                for (int col = 0; col < FONT_GLYPH_W; col++) {
                    int on = (bits >> (23 - col)) & 1;
                    uint16_t c = on ? fg : bg;
                    if (scale == 1) {
                        disp_px(cx + col, y + row, c);
                    } else {
                        disp_rect(cx + col * scale, y + row * scale, scale, scale, c);
                    }
                }
            }
            cx += cell;
        } else if (cp < 128) {
            draw_glyph8(FONT8X8[cp], cx + (cell - 8 * scale) / 2, y, fg, bg, scale);
            cx += cell;
        } else {
            disp_rect(cx, y, cell, cell, bg);
            cx += cell;
        }
    }
}
