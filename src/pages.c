/* ==========================================================================
 * pages.c —— 文字存储与渲染（TF 卡版）
 *
 * 【存储】文字写到 TF 卡的 /sd/text.txt：
 *   - 不限量（网页把超长文字分块发，每块追加进文件）
 *   - 断电不丢（开机自动恢复上次的文字）
 * 【渲染】静态模式：按页起始字节偏移从文件读一页（≤1KB）再画；
 *         跑马灯模式：用内存副本（上限 6000 字）。
 * 【索引】/sd/text.idx 每页 4 字节偏移；/sd/text.meta 存 txt 大小+页数+字数，
 *         开机校验一致就直接复用，不重扫整本书。
 *
 * 【本次整理改动】
 *   ★1 draw_char_at 的单元格宽原写 16*scale，而字库实际是 20*scale，
 *      导致缺字/换行处留白的宽度不对，已统一取 FONT_GLYPH_W。
 *   ★2 SD 模式原本每画一个字就 fopen + 从文件头数到第 idx 字 + fclose，
 *      复杂度 O(n²)，大书翻页卡死。现在复用同一个文件句柄 + 偏移缓存，
 *      顺序访问（一页之内每个字都递增）是 O(1)。
 *   ★3 sd_char_offset / sd_char_offset_cont 两个函数合并为一个 fgetc 版，
 *      行为更清楚，并把跨块切割的坑一次解决。
 *   ★4 内存模式定位同一个字也做顺序缓存（跑马灯逐帧渲染不再 O(n²)）。
 *   ★5 render_page 里手写的一遗 UTF-8 解码改成复用 utf8_next()；
 *      goto 标签改成正常分支。
 * ========================================================================== */
#include "pages.h"
#include "config.h"
#include "display.h"
#include "sdcard.h"

#include <stdio.h>
#include <string.h>

#include "esp_timer.h"
#include "esp_task_wdt.h"

#define MAX_PAGES_RAM  64          /* 无 TF 卡的内存模式最多 64 页 */
#define RAM_TEXT_MAX   (PAGE_TEXT_MAX * 3 + 16)   /* 跑马灯内存副本 18KB */

static char      s_text[RAM_TEXT_MAX];
static int       s_nchars = 0;             /* 总字符数（码点） */
static int       s_sd = 0;                 /* 文字在 TF 卡上 */
static void save_curpage(void);
static void save_meta(void);
static int  load_meta(void);
static char      s_text_path[48] = "/sd/text.txt";  /* 当前阅读的文件 */
static uint32_t  s_offb[MAX_PAGES_RAM + 1];     /* 无卡模式的每页字符下标 */
static uint16_t  s_color = 0xFFFF;
static int       s_scale = 1;
static int       s_scroll = 0;
static int       s_speed = 2;
static int       s_cur = 0;
static int       s_total = 1;
static int64_t   s_scroll_x = 0;
static int64_t   s_last_anim = 0;
static int       s_active = 0;

/* ★2 文字文件句柄 + 逐字顺序访问缓存 */
static FILE     *s_fp = NULL;
static int       s_fp_idx = -1;            /* 缓存的是第几个码点 */
static long      s_fp_off = 0;             /* 该码点的字节偏移 */

static void fp_cache_drop(void)
{
    if (s_fp != NULL) {
        fclose(s_fp);
        s_fp = NULL;
    }
    s_fp_idx = -1;
    s_fp_off = 0;
}

/* ---------------- UTF-8 码点迭代 ---------------- */
static int utf8_next(const uint8_t *s, int *idx, uint32_t *cp)
{
    uint8_t b = s[*idx];
    if (b == 0) {
        return 0;
    }
    if (b < 0x80) {
        *cp = b;
        (*idx)++;
        return 1;
    }
    if ((b & 0xE0) == 0xC0) {
        *cp = ((uint32_t)(b & 0x1F) << 6) | (s[*idx + 1] & 0x3F);
        (*idx) += 2;
        return 1;
    }
    if ((b & 0xF0) == 0xE0) {
        *cp = ((uint32_t)(b & 0x0F) << 12) |
              ((uint32_t)(s[*idx + 1] & 0x3F) << 6) |
              (s[*idx + 2] & 0x3F);
        (*idx) += 3;
        return 1;
    }
    (*idx)++;                      /* 4 字节（emoji 等）：字库没有，当一个字符跳过 */
    return 0;
}

/* 一个字节头 + 后续字节 = 这个字符占几个字节 */
static inline int utf8_len_of(uint8_t b)
{
    if (b < 0x80) {
        return 1;
    }
    if ((b & 0xE0) == 0xC0) {
        return 2;
    }
    if ((b & 0xF0) == 0xE0) {
        return 3;
    }
    return 4;
}

/* ---------------- SD 文件上的字符定位 ---------------- */

/* ★3 从文件头走到第 want 个码点，返回它的字节偏移（-1 = 超出文件尾） */
static long sd_char_offset(FILE *f, int want)
{
    if (want <= 0) {
        return 0;
    }
    fseek(f, 0, SEEK_SET);
    long off = 0;
    for (int n = 0; n < want; n++) {
        int c = fgetc(f);
        if (c == EOF) {
            return -1;
        }
        for (int k = 1; k < utf8_len_of((uint8_t)c); k++) {
            if (fgetc(f) == EOF) {
                break;
            }
        }
        off = ftell(f);
    }
    return off;
}

/* 内存模式：从缓存位置顺序推进到第 idx 个码点，输出其字节偏移 */
static int s_mem_idx = -1;
static int s_mem_off = 0;

static void mem_cache_reset(void)
{
    s_mem_idx = -1;
    s_mem_off = 0;
}

static int mem_char_offset(int idx)
{
    if (idx < 0) {
        return -1;
    }
    if (s_mem_idx < 0 || idx < s_mem_idx) {
        s_mem_idx = 0;
        s_mem_off = 0;
    }
    while (s_mem_idx < idx) {
        if (s_text[s_mem_off] == 0) {
            return -1;
        }
        uint32_t cp;
        utf8_next((const uint8_t *)s_text, &s_mem_off, &cp);
        s_mem_idx++;
    }
    return s_mem_off;
}

/* ---------------- 把第 idx 个码点画到 (x,y) ---------------- */
static void draw_char_at(int idx, int x, int y, int scale, uint16_t fg, uint16_t bg)
{
    const int cell = FONT_GLYPH_W * scale;
    char tmp[8] = { 0 };
    int len = 1;

    if (s_sd) {
        /* ★2 句柄复用 + 偏移缓存 */
        if (s_fp == NULL) {
            s_fp = fopen(s_text_path, "rb");
            if (s_fp == NULL) {
                disp_rect(x, y, cell, cell, bg);
                return;
            }
            s_fp_idx = -1;
        }
        long off;
        if (idx == s_fp_idx + 1) {
            off = s_fp_off;                     /* 顺着上一个字往下读 */
        } else if (idx == s_fp_idx) {
            off = s_fp_off;
        } else {
            off = sd_char_offset(s_fp, idx);
            if (off < 0) {
                disp_rect(x, y, cell, cell, bg);
                return;
            }
        }
        if (fseek(s_fp, off, SEEK_SET) != 0) {
            disp_rect(x, y, cell, cell, bg);
            return;
        }
        int b = fgetc(s_fp);
        if (b == EOF) {
            disp_rect(x, y, cell, cell, bg);
            return;
        }
        len = utf8_len_of((uint8_t)b);
        tmp[0] = (char)b;
        for (int k = 1; k < len && k < 7; k++) {
            tmp[k] = (char)fgetc(s_fp);
        }
        s_fp_idx = idx;
        s_fp_off = ftell(s_fp);
    } else {
        int off = mem_char_offset(idx);
        if (off < 0) {
            disp_rect(x, y, cell, cell, bg);
            return;
        }
        int i = off;
        uint32_t cp = 0;
        if (!utf8_next((const uint8_t *)s_text, &i, &cp)) {
            disp_rect(x, y, cell, cell, bg);
            return;
        }
        len = i - off;
        if (len > 7) {
            len = 7;
        }
        memcpy(tmp, s_text + off, len);
    }

    tmp[len] = 0;
    disp_text16(tmp, x, y, fg, bg, scale);
}

/* ---------------- 渲染 ---------------- */
static void render_page(int p)
{
    const int cell = FONT_GLYPH_W * s_scale;
    const int cols = LCD_W / cell;
    const int lines = DOC_AREA_H / cell;

    disp_fill(0x0000);

    if (s_sd) {
        /* 页起止偏移在 /sd/text.idx（每页 4 字节），索引不进 RAM */
        static uint8_t pagebuf[1024];
        FILE *ix = fopen(SD_IDX_PATH, "rb");
        FILE *f = fopen(s_text_path, "rb");

        if (f != NULL && ix != NULL) {
            uint32_t offs[2] = { 0, 0 };
            if (fseek(ix, (long)p * 4, SEEK_SET) == 0) {
                fread(&offs[0], 4, 1, ix);
                fread(&offs[1], 4, 1, ix);
            }
            long start = (long)offs[0];
            long len = (long)(offs[1] - offs[0]);
            if (len <= 0 || len > (long)sizeof(pagebuf) - 1) {
                len = (long)sizeof(pagebuf) - 1;
            }
            fseek(f, start, SEEK_SET);
            int got = (int)fread(pagebuf, 1, len, f);
            pagebuf[got] = 0;

            int i = 0, row = 0, col = 0;
            uint32_t cp = 0;
            while (pagebuf[i] && row < lines) {
                int at = i;
                if (!utf8_next(pagebuf, &i, &cp)) {
                    if (cp == 0) {
                        break;                  /* 跑出末字节，收工 */
                    }
                }
                if (cp == '\n') {
                    col = 0;
                    row++;
                    continue;
                }
                char tmp[8];
                int n = i - at;
                if (n > 7) {
                    n = 7;
                }
                memcpy(tmp, pagebuf + at, n);
                tmp[n] = 0;
                disp_text16(tmp, col * cell, row * cell, s_color, 0x0000, s_scale);
                col++;
                if (col >= cols) {
                    col = 0;
                    row++;
                }
                /* 硬件 SPI 逐字渲染慢，每 4 个字喂一次狗 */
                if ((col & 3) == 0) {
                    esp_task_wdt_reset();
                }
            }
        } else {
            disp_rect(0, 0, LCD_W, DOC_AREA_H, 0x0000);
        }
        if (f != NULL) {
            fclose(f);
        }
        if (ix != NULL) {
            fclose(ix);
        }
    } else {
        /* 内存路径 */
        int start = (int)s_offb[p];
        int end = (int)s_offb[p + 1];
        int row = 0, col = 0;
        mem_cache_reset();
        for (int idx = start; idx < end && row < lines; idx++) {
            draw_char_at(idx, col * cell, row * cell, s_scale, s_color, 0x0000);
            col++;
            if (col >= cols) {
                col = 0;
                row++;
            }
        }
    }

    /* 底部页码：居中显示 */
    char pg[32];
    snprintf(pg, sizeof(pg), "%d / %d", p + 1, s_total);
    int w = (int)strlen(pg) * 8;          /* 8px 字宽 */
    disp_text(pg, (LCD_W - w) / 2, DOC_AREA_H + 6, 0xFFFF, 0x0000, 1);
}

/* 跑马灯：把可见的字符画出来（走内存副本） */
static void render_marquee(void)
{
    const int cell = FONT_GLYPH_W * s_scale;
    const int y = (DOC_AREA_H - cell) / 2;

    disp_rect(0, y, LCD_W, cell, 0x0000);

    int first = (int)(-s_scroll_x / cell) - 1;
    int last = (int)((LCD_W - s_scroll_x) / cell) + 1;
    if (first < 0) {
        first = 0;
    }
    if (last > s_nchars - 1) {
        last = s_nchars - 1;
    }

    /* ★4 逐 idx 递增访问，命中 mem_char_offset 的顺序缓存 */
    for (int idx = first; idx <= last; idx++) {
        int x = (int)(s_scroll_x + (int64_t)idx * cell);
        if (x > -cell && x < LCD_W) {
            draw_char_at(idx, x, y, s_scale, s_color, 0x0000);
        }
    }
}

/* ---------------- 重建分页索引 ---------------- */
/* 用 fgetc 逐字符读（stdio 有缓冲，不慢），多字节字被缓冲区边界切开也能正确解码 */
static void build_index_sd(void)
{
    fp_cache_drop();                     /* 文件要变了，缓存作废 */
    FILE *f = fopen(s_text_path, "rb");
    FILE *ix = fopen(SD_IDX_PATH, "wb");
    if (f == NULL) {
        if (ix != NULL) {
            fclose(ix);
        }
        s_total = 1;
        s_nchars = 0;
        return;
    }
    const int cols = LCD_W / (FONT_GLYPH_W * s_scale);
    const int lines = DOC_AREA_H / (FONT_GLYPH_W * s_scale);
    int nlines = 0, col = 0;
    long bytepos = 0;
    int p = 0;
    s_nchars = 0;

    /* 索引写进 TF 卡：第 0 页从偏移 0 开始 */
    if (ix != NULL) {
        uint32_t z = 0;
        fwrite(&z, 4, 1, ix);
    }

    int c = fgetc(f);
    while (c != EOF) {
        uint32_t cp = 0;
        int len = 1;
        if (c < 0x80) {
            cp = (uint32_t)c;
        } else if ((c & 0xE0) == 0xC0) {
            cp = ((uint32_t)(c & 0x1F) << 6) | (uint32_t)(fgetc(f) & 0x3F);
            len = 2;
        } else if ((c & 0xF0) == 0xE0) {
            cp = ((uint32_t)(c & 0x0F) << 12);
            cp |= (uint32_t)(fgetc(f) & 0x3F) << 6;
            cp |= (uint32_t)(fgetc(f) & 0x3F);
            len = 3;
        } else {
            for (int k = 1; k < 4; k++) {
                fgetc(f);
            }
            len = 4;
            cp = 0;
        }

        s_nchars++;
        if (cp == '\n') {
            col = 0;
            nlines++;
        } else {
            col++;
            if (col >= cols) {
                col = 0;
                nlines++;
            }
        }
        if (nlines >= lines) {
            nlines = 0;
            p++;
            if (ix != NULL) {
                uint32_t off = (uint32_t)(bytepos + len);
                fwrite(&off, 4, 1, ix);
            }
        }
        bytepos += len;

        if ((s_nchars & 0xFFF) == 0) {     /* 每 4096 字喂一次狗 */
            esp_task_wdt_reset();
        }
        c = fgetc(f);
    }
    fclose(f);
    if (ix != NULL) {
        fclose(ix);
    }
    s_total = p + 1;
    save_meta();
}

/* meta 文件：记录 txt 大小 + 页数 + 字数，开机校验一致就直接复用索引，
   不用每次开机重扫整本书（1MB+ 扫一遍要好几秒）。 */
static void save_meta(void)
{
    FILE *t = fopen(s_text_path, "rb");
    if (t == NULL) {
        return;
    }
    fseek(t, 0, SEEK_END);
    long sz = ftell(t);
    fclose(t);
    FILE *f = fopen(SD_META_PATH, "wb");
    if (f != NULL) {
        int32_t m[3] = { (int32_t)sz, (int32_t)s_total, (int32_t)s_nchars };
        fwrite(m, 4, 3, f);
        fclose(f);
    }
}

/* 尝试复用索引：meta 与 txt 大小一致、.idx 页数对得上就返回 1 */
static int load_meta(void)
{
    FILE *f = fopen(SD_META_PATH, "rb");
    if (f == NULL) {
        return 0;
    }
    int32_t m[3] = { 0, 0, 0 };
    int got = (int)fread(m, 4, 3, f);
    fclose(f);
    if (got != 3 || m[1] <= 0) {
        return 0;
    }
    FILE *t = fopen(s_text_path, "rb");
    if (t == NULL) {
        return 0;
    }
    fseek(t, 0, SEEK_END);
    long sz = ftell(t);
    fclose(t);
    if ((long)m[0] != sz) {
        return 0;                    /* txt 变过，索引作废 */
    }
    FILE *ix = fopen(SD_IDX_PATH, "rb");
    if (ix == NULL) {
        return 0;
    }
    fseek(ix, 0, SEEK_END);
    long isz = ftell(ix);
    fclose(ix);
    if (isz != (long)m[1] * 4) {
        return 0;                    /* 索引文件不完整 */
    }
    s_total = m[1];
    s_nchars = m[2];
    printf("索引复用（跳过扫描）：%d 字，%d 页\n", s_nchars, s_total);
    return 1;
}

/* ---------------- 对外 ---------------- */
void pages_init(void)
{
    s_active = 0;
    s_sd = 0;
    s_text[0] = 0;
    fp_cache_drop();
    mem_cache_reset();
    disp_fill(0x0000);

    if (!sd_available()) {
        return;
    }

    /* 开机恢复上次的文字（存 TF 卡上） */
    FILE *f = fopen(s_text_path, "rb");
    if (f == NULL) {
        return;
    }
    fclose(f);

    s_color = 0xFFFF;
    s_scale = 1;
    s_scroll = 0;
    s_sd = 1;
    s_cur = 0;
    s_active = 1;

    /* 先试复用索引（meta 一致就不用重扫）；失败才重扫 */
    if (!load_meta()) {
        build_index_sd();
    }

    /* 恢复上次读到的页码 */
    int saved = 0;
    FILE *cf = fopen(SD_CURPAGE_PATH, "r");
    if (cf != NULL) {
        if (fscanf(cf, "%d", &saved) != 1) {
            saved = 0;
        }
        fclose(cf);
    }
    if (saved < 0) {
        saved = 0;
    }
    if (saved > s_total - 1) {
        saved = s_total - 1;
    }
    s_cur = saved;
    render_page(s_cur);
    printf("已从 TF 卡恢复上次的文字（%d 字，%d 页，回到第 %d 页）\n",
           s_nchars, s_total, s_cur + 1);
}

void pages_set_text(const char *utf8, uint32_t rgb, int size_px,
                    int scroll, int speed)
{
    if (utf8 == NULL) {
        return;
    }
    s_color = (uint16_t)rgb;
    /* 字号：1 → 20px（原生 1:1）、2 → 40px、3 → 60px */
    if (size_px >= 3) {
        s_scale = 3;
    } else if (size_px >= 2) {
        s_scale = 2;
    } else {
        s_scale = 1;
    }
    s_scroll = scroll ? 1 : 0;
    s_speed = (speed >= 1 && speed <= 50) ? speed : 2;
    s_cur = 0;
    s_scroll_x = 0;
    s_active = 1;
    mem_cache_reset();

    size_t len = strlen(utf8);

    if (sd_available()) {
        FILE *f = fopen(s_text_path, "wb");
        if (f != NULL) {
            fwrite(utf8, 1, len, f);
            fclose(f);
            fp_cache_drop();
            s_sd = 1;
            build_index_sd();
            /* 跑马灯用内存副本 */
            size_t mlen = len;
            if (mlen > sizeof(s_text) - 1) {
                mlen = sizeof(s_text) - 1;
            }
            memcpy(s_text, utf8, mlen);
            s_text[mlen] = 0;
            if (s_scroll) {
                s_total = 1;
                render_marquee();
            } else {
                render_page(0);
            }
            printf("文字已存 TF 卡：%d 字，%d 页%s\n", s_nchars, s_total,
                   s_scroll ? "（跑马灯）" : "");
            return;
        }
    }

    /* 没 TF 卡：内存路径 */
    s_sd = 0;
    if (len > sizeof(s_text) - 1) {
        len = sizeof(s_text) - 1;
    }
    memcpy(s_text, utf8, len);
    s_text[len] = 0;

    int i = 0;
    uint32_t cp = 0;
    s_nchars = 0;
    while (utf8_next((const uint8_t *)s_text, &i, &cp)) {
        s_nchars++;
    }

    if (s_scroll) {
        s_total = 1;
        s_offb[0] = 0;
        s_offb[1] = (uint32_t)s_nchars;
        render_marquee();
        return;
    }

    /* 内存分页 */
    const int cols = LCD_W / (FONT_GLYPH_W * s_scale);
    const int lines = DOC_AREA_H / (FONT_GLYPH_W * s_scale);
    int nlines = 0, col = 0;
    i = 0;
    int idx = 0;
    s_offb[0] = 0;
    int p = 0;
    while (idx < s_nchars) {
        if (!utf8_next((const uint8_t *)s_text, &i, &cp)) {
            if (cp == 0) {
                break;
            }
        }
        idx++;
        if (cp == '\n') {
            col = 0;
            nlines++;
        } else {
            col++;
            if (col >= cols) {
                col = 0;
                nlines++;
            }
        }
        if (nlines >= lines) {
            nlines = 0;
            if (p < MAX_PAGES_RAM - 1) {
                p++;
                s_offb[p] = (uint32_t)idx;
            } else {
                break;
            }
        }
    }
    s_total = p + 1;
    mem_cache_reset();
    render_page(0);
    printf("文字已设置（无 TF 卡，内存模式）：%d 字，%d 页\n", s_nchars, s_total);
}

/* 追加一段文字（网页把超长文字分块发时用） */
void pages_append_text(const char *utf8)
{
    if (utf8 == NULL || !sd_available() || !s_active) {
        return;
    }
    FILE *f = fopen(s_text_path, "ab");
    if (f == NULL) {
        return;
    }
    fwrite(utf8, 1, strlen(utf8), f);
    fclose(f);
    fp_cache_drop();

    size_t mlen = strlen(utf8);
    size_t have = strlen(s_text);
    if (have + mlen > sizeof(s_text) - 1) {
        mlen = sizeof(s_text) - 1 - have;
    }
    memcpy(s_text + have, utf8, mlen);
    s_text[have + mlen] = 0;
    mem_cache_reset();

    s_sd = 1;
    build_index_sd();
    if (!s_scroll) {
        render_page(s_cur < s_total ? s_cur : 0);
    }
    printf("已追加文字：现在共 %d 字，%d 页\n", s_nchars, s_total);
}

/* 从 TF 卡加载任意 txt（整本书都在卡上，按页读取，不占内存） */
int pages_load_file(const char *path)
{
    if (!sd_available() || path == NULL || path[0] == 0) {
        return 0;
    }
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        printf("打不开 %s\n", path);
        return 0;
    }
    fclose(f);

    fp_cache_drop();
    strncpy(s_text_path, path, sizeof(s_text_path) - 1);
    s_text_path[sizeof(s_text_path) - 1] = 0;
    s_sd = 1;
    s_cur = 0;
    s_active = 1;
    s_color = 0xFFD7;            /* 默认金色 */
    s_scale = 1;
    s_scroll = 0;
    build_index_sd();
    render_page(0);
    printf("已加载 %s：%d 字，%d 页\n", s_text_path, s_nchars, s_total);
    return 1;
}

/* 把当前页码存到 TF 卡（开机/睡眠唤醒后回到这里） */
static void save_curpage(void)
{
    if (!sd_available()) {
        return;
    }
    FILE *f = fopen(SD_CURPAGE_PATH, "w");
    if (f != NULL) {
        fprintf(f, "%d", s_cur);
        fclose(f);
    }
}

void pages_prev(void)
{
    if (!s_active || s_scroll || s_cur <= 0) {
        return;
    }
    s_cur--;
    render_page(s_cur);
    save_curpage();
}

void pages_next(void)
{
    if (!s_active || s_scroll || s_cur >= s_total - 1) {
        return;
    }
    s_cur++;
    render_page(s_cur);
    save_curpage();
}

void pages_goto(int p)
{
    if (!s_active || s_scroll) {
        return;
    }
    if (p < 0) {
        p = 0;
    }
    if (p > s_total - 1) {
        p = s_total - 1;
    }
    s_cur = p;
    render_page(p);
    save_curpage();
}

void pages_jump(int delta)
{
    if (!s_active || s_scroll) {
        return;
    }
    pages_goto(s_cur + delta);
}

int pages_current(void)
{
    return s_cur;
}

int pages_total(void)
{
    return s_total;
}

int pages_has_text(void)
{
    return s_active;
}

void pages_clear(void)
{
    s_active = 0;
    s_text[0] = 0;
    s_cur = 0;
    s_total = 1;
    fp_cache_drop();
    mem_cache_reset();
    if (sd_available()) {
        remove(s_text_path);        /* 卡上的也清掉，免得重启又恢复出来 */
    }
    disp_fill(0x0000);
}

/* 重画当前页（待机唤醒后恢复显示） */
void pages_redraw(void)
{
    if (s_active && !s_scroll) {
        render_page(s_cur);
    }
}

void pages_animate(void)
{
    if (!s_active || !s_scroll) {
        return;
    }
    int64_t now = esp_timer_get_time() / 1000;
    if (now - s_last_anim < 50) {
        return;
    }
    s_last_anim = now;

    const int cell = FONT_GLYPH_W * s_scale;
    s_scroll_x -= s_speed;
    if (-s_scroll_x >= (int64_t)s_nchars * cell) {
        s_scroll_x = 0;
    }
    render_marquee();
}
