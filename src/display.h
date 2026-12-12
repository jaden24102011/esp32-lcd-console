/* ==========================================================================
 * display.h —— 屏幕（ILI9341 240x320）+ 文字渲染
 * ========================================================================== */
#ifndef FW_DISPLAY_H
#define FW_DISPLAY_H

#ifdef __cplusplus
extern "C" {
#endif
#include <stdint.h>

void disp_init(void);

/* 基础绘图 */
void disp_fill(uint16_t color);
void disp_px(int x, int y, uint16_t color);
void disp_rect(int x, int y, int w, int h, uint16_t color);

/* 把一张 RGB565（大端）图贴到屏幕上，自动最近邻缩放到目标矩形 */
void disp_blit565(int dx, int dy, int dw, int dh,
                  int sw, int sh, const uint8_t *data, int data_len);

/* 整帧流式写：一次设窗口，连续推像素（不逐行切 CS，动画上屏用） */
void disp_frame_begin(int x0, int y0, int w, int h);
void disp_frame_bytes(const uint8_t *p, int n);
void disp_frame_end(void);

/* ASCII 文字（内置 8x8 字库），scale 放大倍数 */
void disp_text(const char *s, int x, int y, uint16_t fg, uint16_t bg, int scale);

/* UTF-8 文字（中文 20x20 字库 + ASCII 8x8），单元格 = 20*scale 见方 */
void disp_text16(const char *utf8, int x, int y, uint16_t fg, uint16_t bg, int scale);

/* 取一个中文字形（0x4E00~0x9FA5，20x20 = 60 字节），返回 1=成功 */
int font20_glyph(uint32_t cp, uint8_t out[60]);

void disp_backlight(int pct);   /* 0~100 背光亮度 */

#ifdef __cplusplus
}
#endif

#endif /* FW_DISPLAY_H */
