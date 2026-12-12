/* ==========================================================================
 * api.c —— 全部 HTTP 接口实现
 *
 *   接口一览：
 *     GET  /                       → 管理后台页面（/sd/page.html）
 *     GET  /api/status             → 板子状态（屏幕尺寸、页码、触摸、内存）
 *     POST /api/image              → 贴图（JSON: w,h,y0,bh,data=base64 RGB565）
 *     POST /api/text               → 发文字（JSON: text,color,size,scroll,speed,append）
 *     POST /api/page/prev|next|goto→ 翻页
 *     GET  /api/touch             → 触摸实时值（调试面板轮询）
 *     POST /api/touchdebug         → 5 点校准（GET 读结果 / POST 开始）
 *     GET  /api/sdlist             → 列 TF 卡根目录
 *     POST /api/load               → 加载小说 txt（JSON: path）
 *     POST /api/fish               → 分块上传鱼动画素材（JSON: frame|name,off,data）
 *     POST /api/font               → 分块上传字库（JSON: off,data,punct）
 *     POST /api/clear              → 清屏
 *     POST /api/rgb                → 灯（JSON: r,g,b,bright,mode）
 *     POST /api/wol                → 电脑开机（JSON: mac,broadcast）
 *     POST /api/pc                 → 电脑关机等（JSON: ip,port,action）
 *     POST /api/reset              → 重启板子
 *
 * 【本次整理改动】
 *   ★1 image / fish / font 三个上传接口原本各自拄一遍“找 data 字段 + 量长度 +
 *      base64 解码”的 40 行逻辑，现合并为 body_take_b64()；同时给扫描长度加了
 *      上限，避免 body 异常时无限越界读。
 *   ★2 api_sdlist 的 json[off-1] 在极端情况下会负下标，补保护；单个文件名预留
 *      从 80 改为 260（d_name 最长 255）；跳过 . 和 ..。
 *   ★3 api_dispatch 的 17 分支 if-else 改成路由表，增删路由只改一处。
 *   ★4 api_image 的 dh 按比例算完可能为 0（bh 很小、h 很大时），补一个像素下限，
 *      否则整条默默不画。
 *   ★5 修正“24x24 字库 / font24.bin”的过期注释：实际是 20x20，
 *      FONT24_PATH 只是历史宏名，没改（改它要动 config.h）。
 * ========================================================================== */
#include "api.h"
#include "config.h"
#include "display.h"
#include "touchpad.h"
#include "leds.h"
#include "wifinet.h"
#include "pages.h"
#include "jsonx.h"
#include "pcpow.h"
#include "app.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Arduino.h"
#include <dirent.h>
#include <sys/stat.h>
#include "esp_timer.h"
#include "esp_system.h"

/* 一帧图片解码后的临时缓冲。
   新后台把 240x320 的图切成 16 行一条发过来（见 page.html 的 sendCanvas），
   每条 = 240*16*2 = 7680 字节。fish / font 上传也复用这个缓冲，
   所以单次上传块解码后不能超过 7680 字节。 */
#define API_SLICE_BYTES (240 * 16 * 2)
static uint8_t s_img[API_SLICE_BYTES + 64];

/* ---------------- 小工具 ---------------- */

/* "#ff3060" → RGB565 */
static uint16_t hex_to_565(const char *s)
{
    long v = 0;
    if (s[0] == '#') {
        v = strtol(s + 1, NULL, 16);
    } else {
        v = strtol(s, NULL, 16);
    }
    int r = (int)((v >> 16) & 0xFF);
    int g = (int)((v >> 8) & 0xFF);
    int b = (int)(v & 0xFF);
    return (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
}

/* ★1 把 body 里 "data" 字段的 base64 串抠出来并解码。
   返回解码字节数；-1 = 没有 data 字段，-2 = 空串，-3 = 解码失败。 */
static int body_take_b64(const char *body, uint8_t *out, int out_cap)
{
    const char *p = strstr(body, "\"data\"");
    if (p == NULL) {
        return -1;
    }
    p = strchr(p, ':');
    if (p == NULL) {
        return -1;
    }
    p++;
    while (*p == ' ' || *p == '"') {
        p++;
    }

    /* 扫到下一个引号为止；给个上限，避免 body 非法时越界跑飞 */
    const int max = out_cap * 4 / 3 + 8;
    int n = 0;
    while (p[n] && p[n] != '"' && n < max) {
        n++;
    }
    if (n <= 0) {
        return -2;
    }

    int got = b64_decode(p, n, out, out_cap);
    return got > 0 ? got : -3;
}

/* ---------------- 各接口 ---------------- */
static void api_status(http_req_t *req)
{
    char json[400];
    int up = (int)((esp_timer_get_time() / 1000 - g_boot_ms) / 1000);
    snprintf(json, sizeof(json),
        "{\"ok\":1,\"w\":%d,\"h\":%d,"
        "\"currentPage\":%d,\"totalPages\":%d,"
        "\"ip\":\"%s\",\"up\":%d,\"mem\":%d,"
        "\"penirq\":%d,\"touchX\":%d,\"touchY\":%d}",
        LCD_W, LCD_H,
        pages_current(), pages_total(),
        wifi_ip(), up, (int)esp_get_free_heap_size() / 1024,
        touch_penirq(), touch_last_x(), touch_last_y());
    http_send_json(req->fd, json);
}

static void api_image(http_req_t *req)
{
    /* { w, h, y0, bh, data } —— y0/bh 是“这一条从第几行起、几行” */
    int w = json_int(req->body, "w", 0);
    int h = json_int(req->body, "h", 0);
    int y0 = json_int(req->body, "y0", 0);
    int bh = json_int(req->body, "bh", 0);

    if (w <= 0 || h <= 0 || bh <= 0 || y0 < 0 || y0 + bh > h) {
        http_send_json(req->fd, "{\"ok\":0,\"msg\":\"bad size\"}");
        return;
    }

    int need = w * bh * 2;
    if (need > API_SLICE_BYTES) {
        http_send_json(req->fd, "{\"ok\":0,\"msg\":\"band too big\"}");
        return;
    }

    int got = body_take_b64(req->body, s_img, sizeof(s_img));
    if (got == -1 || got == -2) {
        http_send_json(req->fd, "{\"ok\":0,\"msg\":\"no data\"}");
        return;
    }
    if (got < 0 || got < need) {
        http_send_json(req->fd, "{\"ok\":0,\"msg\":\"bad base64\"}");
        return;
    }

    /* 把这条贴到屏幕上（整图按比例铺满屏宽） */
    int dx = 0;
    int dy = y0 * LCD_H / h;
    int dh = bh * LCD_H / h;
    if (dh <= 0) {
        dh = 1;                      /* ★4 条太细时至少画一行，不然整条默默不画 */
    }
    if (dy + dh > LCD_H) {
        dh = LCD_H - dy;
    }
    if (dh <= 0) {
        http_send_json(req->fd, "{\"ok\":0,\"msg\":\"out of range\"}");
        return;
    }

    disp_blit565(dx, dy, LCD_W, dh, w, bh, s_img, got);
    http_send_json(req->fd, "{\"ok\":1,\"msg\":\"band ok\"}");
}

static void api_text(http_req_t *req)
{
    /* { text, color:"#rrggbb", size, scroll, speed, append } */
    static char text[PAGE_TEXT_MAX * 3 + 64];   /* 按 UTF-8 字节（18KB） */
    static char color[16] = "";
    int n = json_str(req->body, "text", text, sizeof(text));
    json_str(req->body, "color", color, sizeof(color));
    int size = json_int(req->body, "size", 24);
    int scroll = json_bool(req->body, "scroll", 0);
    int speed = json_int(req->body, "speed", 2);

    if (n <= 0) {
        http_send_json(req->fd, "{\"ok\":0,\"msg\":\"empty text\"}");
        return;
    }

    uint16_t c = hex_to_565(color[0] ? color : "#ffffff");
    if (json_int(req->body, "append", 0)) {
        pages_append_text(text);
    } else {
        pages_set_text(text, c, size, scroll, speed);
    }

    char json[160];
    snprintf(json, sizeof(json),
        "{\"ok\":1,\"pages\":%d,\"currentPage\":%d}",
        pages_total(), pages_current());
    http_send_json(req->fd, json);
}

static void api_page_goto(http_req_t *req)
{
    int p = json_int(req->body, "page", 0);
    pages_goto(p);
    http_send_json(req->fd, "{\"ok\":1}");
}

static void api_page_prev(http_req_t *req)
{
    pages_prev();
    http_send_json(req->fd, "{\"ok\":1}");
}

static void api_page_next(http_req_t *req)
{
    pages_next();
    http_send_json(req->fd, "{\"ok\":1}");
}

static void api_touch(http_req_t *req)
{
    /* 触摸调试接口：后台的面板每 0.2 秒轮询它 */
    char json[140];
    snprintf(json, sizeof(json),
        "{\"ok\":1,\"penirq\":%d,\"x\":%d,\"y\":%d}",
        touch_penirq(), touch_last_x(), touch_last_y());
    http_send_json(req->fd, json);
}

static void api_touchdebug(http_req_t *req)
{
    /* GET 读结果；POST 开始 */
    if (strcmp(req->method, "GET") == 0) {
        int px[5], py[5];
        for (int k = 0; k < 5; k++) {
            touch_debug_get(k, &px[k], &py[k]);
        }
        char json[340];
        snprintf(json, sizeof(json),
            "{\"ok\":1,\"state\":%d,"
            "\"p\":[{\"x\":%d,\"y\":%d},{\"x\":%d,\"y\":%d},"
            "{\"x\":%d,\"y\":%d},{\"x\":%d,\"y\":%d},{\"x\":%d,\"y\":%d}]}",
            touch_debug_state(),
            px[0], py[0], px[1], py[1], px[2], py[2], px[3], py[3], px[4], py[4]);
        http_send_json(req->fd, json);
        return;
    }
    touch_debug_start();
    http_send_json(req->fd, "{\"ok\":1,\"msg\":\"tap the 5 points\"}");
}

/* 鱼动画素材分块上传：{frame:1..99 或 name:"rle"|"pal"|"off", off, data:base64} */
static void api_fish(http_req_t *req)
{
    int n = json_int(req->body, "frame", 0);
    int off = json_int(req->body, "off", -1);
    char name[8] = "";
    json_str(req->body, "name", name, sizeof(name));
    if (off < 0 || (n < 1 && name[0] == 0) || n > 99) {
        http_send_json(req->fd, "{\"ok\":0,\"msg\":\"bad args\"}");
        return;
    }

    int got = body_take_b64(req->body, s_img, sizeof(s_img));
    if (got == -1 || got == -2) {
        http_send_json(req->fd, "{\"ok\":0,\"msg\":\"no data\"}");
        return;
    }
    if (got < 0) {
        http_send_json(req->fd, "{\"ok\":0,\"msg\":\"bad base64\"}");
        return;
    }

    mkdir("/sd/fish", 0777);
    char path[48];
    const char *base = "/sd/fish/v%02d.raw";
    if (strcmp(name, "rle") == 0) {
        base = "/sd/fish/fish_rle.bin";
    } else if (strcmp(name, "pal") == 0) {
        base = "/sd/fish/palette565.bin";
    } else if (strcmp(name, "off") == 0) {
        base = "/sd/fish/frame_off.bin";
    }
    int len = snprintf(path, sizeof(path), base, n);
    if (len < 0 || len >= (int)sizeof(path)) {
        http_send_json(req->fd, "{\"ok\":0,\"msg\":\"bad name\"}");
        return;
    }

    FILE *f = fopen(path, off == 0 ? "wb" : "r+b");
    if (f == NULL) {
        http_send_json(req->fd, "{\"ok\":0,\"msg\":\"no sd\"}");
        return;
    }
    fseek(f, off, SEEK_SET);
    int wrote = (int)fwrite(s_img, 1, got, f);
    fclose(f);
    char json[80];
    snprintf(json, sizeof(json), "{\"ok\":1,\"frame\":%d,\"off\":%d,\"wrote\":%d}", n, off, wrote);
    http_send_json(req->fd, json);
}

/* 字库分块上传：{off: 字节偏移, data: base64, punct: 0|1}
   punc0 写 FONT24_PATH（20x20 汉字库，宏名是历史遗留）、punc1 写标点库 */
static void api_font(http_req_t *req)
{
    int off = json_int(req->body, "off", -1);
    if (off < 0) {
        http_send_json(req->fd, "{\"ok\":0,\"msg\":\"bad off\"}");
        return;
    }

    int got = body_take_b64(req->body, s_img, sizeof(s_img));
    if (got == -1 || got == -2) {
        http_send_json(req->fd, "{\"ok\":0,\"msg\":\"no data\"}");
        return;
    }
    if (got < 0) {
        http_send_json(req->fd, "{\"ok\":0,\"msg\":\"bad base64\"}");
        return;
    }

    const char *dest = json_int(req->body, "punct", 0) ? PUNCT24_PATH : FONT24_PATH;
    FILE *f = fopen(dest, off == 0 ? "wb" : "r+b");
    if (f == NULL) {
        http_send_json(req->fd, "{\"ok\":0,\"msg\":\"no sd\"}");
        return;
    }
    fseek(f, off, SEEK_SET);
    int wrote = (int)fwrite(s_img, 1, got, f);
    fclose(f);

    char json[80];
    snprintf(json, sizeof(json), "{\"ok\":1,\"off\":%d,\"wrote\":%d}", off, wrote);
    http_send_json(req->fd, json);
}

static void api_load(http_req_t *req)
{
    /* {path:"/sd/jianai.txt"} —— 读 TF 卡上的任意 txt */
    static char path[56] = "";
    json_str(req->body, "path", path, sizeof(path));
    int ok = pages_load_file(path);
    char json[160];
    snprintf(json, sizeof(json), "{\"ok\":%d,\"pages\":%d}", ok, pages_total());
    http_send_json(req->fd, json);
}

static void api_sdlist(http_req_t *req)
{
    /* 列 TF 卡根目录（诊断用，纯 C 的 opendir） */
    DIR *d = opendir("/sd");
    if (d == NULL) {
        http_send_json(req->fd, "{\"ok\":0,\"msg\":\"no sd\"}");
        return;
    }
    static char json[1200];
    int off = snprintf(json, sizeof(json), "{\"ok\":1,\"files\":[");
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) {
            continue;
        }
        char path[300];
        snprintf(path, sizeof(path), "/sd/%s", e->d_name);
        FILE *ff = fopen(path, "rb");
        long sz = -1;
        if (ff != NULL) {
            fseek(ff, 0, SEEK_END);
            sz = ftell(ff);
            fclose(ff);
        }
        /* ★2 d_name 最长 255，预留 300 才安全 */
        if (off < (int)sizeof(json) - 300) {
            off += snprintf(json + off, sizeof(json) - off,
                            "{\"n\":\"%s\",\"s\":%ld},",
                            e->d_name, sz);
        }
    }
    if (off > 1 && json[off - 1] == ',') {
        off--;
    }
    snprintf(json + off, sizeof(json) - off, "]}");
    http_send_json(req->fd, json);
    closedir(d);
}

static void api_clear(http_req_t *req)
{
    pages_clear();
    http_send_json(req->fd, "{\"ok\":1}");
}

static void api_rgb(http_req_t *req)
{
    /* { r, g, b, bright, mode } */
    int r = json_int(req->body, "r", 0);
    int g = json_int(req->body, "g", 0);
    int b = json_int(req->body, "b", 0);
    int bright = json_int(req->body, "bright", 100);
    static char mode[16] = "";
    json_str(req->body, "mode", mode, sizeof(mode));

    leds_set(r, g, b, bright, mode[0] ? mode : "static");
    http_send_json(req->fd, "{\"ok\":1}");
}

static void api_wol(http_req_t *req)
{
    static char mac[24] = "", bc[24] = "";
    json_str(req->body, "mac", mac, sizeof(mac));
    json_str(req->body, "broadcast", bc, sizeof(bc));

    int ok = wol_send(mac, bc[0] ? bc : "255.255.255.255");
    http_send_json(req->fd, ok
        ? "{\"ok\":1,\"msg\":\"magic packet sent\"}"
        : "{\"ok\":0,\"msg\":\"bad mac\"}");
}

static void api_pc(http_req_t *req)
{
    static char ip[24] = "", action[16] = "";
    json_str(req->body, "ip", ip, sizeof(ip));
    json_str(req->body, "action", action, sizeof(action));
    int port = json_int(req->body, "port", 8765);

    int ok = pc_agent(ip, port, action[0] ? action : "shutdown");
    http_send_json(req->fd, ok
        ? "{\"ok\":1,\"msg\":\"agent ack\"}"
        : "{\"ok\":0,\"msg\":\"agent unreachable\"}");
}

static void api_reset(http_req_t *req)
{
    http_send_json(req->fd, "{\"ok\":1,\"msg\":\"rebooting\"}");
    delay(200);
    esp_restart();
}

static void api_root(http_req_t *req)
{
    http_send_file(req->fd, PAGE_HTML_PATH);
}

static void api_favicon(http_req_t *req)
{
    http_send_code(req->fd, 204, "No Content");
}

/* ---------------- 路由 ---------------- */

typedef void (*api_fn_t)(http_req_t *req);

/* ★3 路由表：比 17 分支 if-else 好维护，新增接口只加一行 */
static const struct {
    const char *path;
    api_fn_t    fn;
} API_ROUTES[] = {
    { "/",               api_root },
    { "/index.html",     api_root },
    { "/favicon.ico",    api_favicon },
    { "/api/status",     api_status },
    { "/api/image",      api_image },
    { "/api/text",       api_text },
    { "/api/page/prev",  api_page_prev },
    { "/api/page/next",  api_page_next },
    { "/api/page/goto",  api_page_goto },
    { "/api/touch",      api_touch },
    { "/api/touchdebug", api_touchdebug },
    { "/api/sdlist",     api_sdlist },
    { "/api/load",       api_load },
    { "/api/fish",       api_fish },
    { "/api/font",       api_font },
    { "/api/clear",      api_clear },
    { "/api/rgb",        api_rgb },
    { "/api/wol",        api_wol },
    { "/api/pc",         api_pc },
    { "/api/reset",      api_reset },
};

void api_dispatch(http_req_t *req)
{
    const char *p = req->path;
    for (size_t i = 0; i < sizeof(API_ROUTES) / sizeof(API_ROUTES[0]); i++) {
        if (strcmp(p, API_ROUTES[i].path) == 0) {
            API_ROUTES[i].fn(req);
            return;
        }
    }
    http_send_code(req->fd, 404, "Not Found");
}
