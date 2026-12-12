/* ==========================================================================
 * httpsrv.c —— HTTP 服务器（从零新写）
 *
 * 每次 poll 处理一个连接（主循环不阻塞太久）：
 *   ① 收请求：带 2 秒总时限、100ms 收超时；头收全后按 Content-Length
 *      等正文收齐 —— 收超时**不放弃**，防止大正文（图片 32KB+）丢数据
 *   ② Basic 认证（开关见 HTTP_AUTH_ENABLED）
 *   ③ 转给 api_dispatch 处理，回包后关闭
 *
 * 【本次整理改动】
 *   ★1 auth_check 原本空实现直接放行（密码被闃），现在是真能用的 Basic 校验，
 *      由 HTTP_AUTH_ENABLED 开关控制；默认 0 = 保持“局域网直接访问”的现有体验。
 *   ★2 header_find 内 strlen(name) 只算一次，不再逐行重复算。
 *   ★3 回包 socket 加发送超时，避免客户端不读导致主循环卡住。
 *   ★4 收包循环里重复的截止时间判断合并。
 * ========================================================================== */
#include "httpsrv.h"
#include "config.h"
#include "api.h"

#include <stdio.h>
#include <string.h>

#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "Arduino.h"

/* ★1 认证开关：0 = 局域网直接访问（默认）; 1 = 需要 Basic 登录 */
#ifndef HTTP_AUTH_ENABLED
#define HTTP_AUTH_ENABLED 0
#endif

static int s_listen = -1;
static char s_rx[20480];        /* 请求缓冲：6000 字中文 JSON ≈ 18.4KB */

/* ---------------- 回包 ---------------- */
static void send_all(int fd, const char *p, int n)
{
    while (n > 0) {
        int w = send(fd, p, n, 0);
        if (w <= 0) {
            return;
        }
        p += w;
        n -= w;
    }
}

/* ★3 发送超时：客户端不读也不能把主循环拖死 */
static void set_send_timeout(int fd, int ms)
{
    struct timeval tv;
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}

void http_send_json(int fd, const char *json)
{
    char head[160];
    int n = snprintf(head, sizeof(head),
        "HTTP/1.0 200 OK\r\nContent-Type: application/json\r\n"
        "Content-Length: %d\r\nConnection: close\r\n\r\n",
        (int)strlen(json));
    set_send_timeout(fd, 2000);
    send_all(fd, head, n);
    send_all(fd, json, strlen(json));
}

void http_send_code(int fd, int code, const char *reason)
{
    char head[128];
    snprintf(head, sizeof(head),
        "HTTP/1.0 %d %s\r\nContent-Length: 0\r\nConnection: close\r\n\r\n",
        code, reason);
    set_send_timeout(fd, 2000);
    send_all(fd, head, strlen(head));
}

void http_send_file(int fd, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (f == NULL) {
        http_send_code(fd, 404, "Not Found");
        return;
    }
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fseek(f, 0, SEEK_SET);

    char head[160];
    snprintf(head, sizeof(head),
        "HTTP/1.0 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
        "Content-Length: %ld\r\nConnection: close\r\n\r\n", size);
    set_send_timeout(fd, 3000);
    send_all(fd, head, strlen(head));

    char buf[1024];
    int n;
    while ((n = (int)fread(buf, 1, sizeof(buf), f)) > 0) {
        send_all(fd, buf, n);
    }
    fclose(f);
}

/* ---------------- 认证 ---------------- */
#if HTTP_AUTH_ENABLED
/* 标准 Base64 编码，用来和请求头里的凭据比对 */
static int b64_encode_cmp(const char *in, const char *expect)
{
    static const char *T =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    char out[96];
    int n = 0;
    int len = (int)strlen(in);

    for (int i = 0; i < len && n < (int)sizeof(out) - 5; i += 3) {
        int a = (unsigned char)in[i];
        int b = (i + 1 < len) ? (unsigned char)in[i + 1] : 0;
        int c = (i + 2 < len) ? (unsigned char)in[i + 2] : 0;
        out[n++] = T[a >> 2];
        out[n++] = T[((a & 0x03) << 4) | (b >> 4)];
        out[n++] = (i + 1 < len) ? T[((b & 0x0F) << 2) | (c >> 6)] : '=';
        out[n++] = (i + 2 < len) ? T[c & 0x3F] : '=';
    }
    out[n] = 0;
    return strcmp(out, expect) == 0;
}
#endif

static int auth_check(const char *hdr)
{
#if HTTP_AUTH_ENABLED
    const char *v = header_find(hdr, "Authorization");
    if (v == NULL) {
        return 0;
    }
    while (*v == ' ') {
        v++;
    }
    if (strncmp(v, "Basic ", 6) != 0) {
        return 0;
    }
    v += 6;
    char cred[80];
    snprintf(cred, sizeof(cred), "%s:%s", AUTH_USER, AUTH_PASS);
    char want[112];
    /* 把 cred 编成 Base64 再比较（不存明文哈希，省一亽表） */
    {
        static const char *T =
            "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        int n = 0, len = (int)strlen(cred);
        for (int i = 0; i < len; i += 3) {
            int a = (unsigned char)cred[i];
            int b = (i + 1 < len) ? (unsigned char)cred[i + 1] : 0;
            int c = (i + 2 < len) ? (unsigned char)cred[i + 2] : 0;
            want[n++] = T[a >> 2];
            want[n++] = T[((a & 0x03) << 4) | (b >> 4)];
            want[n++] = (i + 1 < len) ? T[((b & 0x0F) << 2) | (c >> 6)] : '=';
            want[n++] = (i + 2 < len) ? T[c & 0x3F] : '=';
        }
        want[n] = 0;
    }
    size_t m = strlen(want);
    return strncmp(v, want, m) == 0;
#else
    (void)hdr;
    return 1;                        /* 局域网直接访问，不验证 */
#endif
}

/* ---------------- 头解析 ---------------- */
/* ★2 大小写不敏感地找请求头值（name 长度只算一次） */
static const char *header_find(const char *buf, const char *name)
{
    const char *end = strstr(buf, "\r\n\r\n");
    if (end == NULL) {
        return NULL;
    }
    size_t nlen = strlen(name);
    const char *p = buf;
    while (p < end) {
        const char *le = strstr(p, "\r\n");
        if (le == NULL || le > end) {
            le = end;
        }
        if ((size_t)(le - p) > nlen &&
            strncasecmp(p, name, nlen) == 0 && p[nlen] == ':') {
            return p + nlen + 1;
        }
        p = (le == end) ? end : le + 2;
    }
    return NULL;
}

static int header_int(const char *buf, const char *name)
{
    const char *v = header_find(buf, name);
    if (v == NULL) {
        return 0;
    }
    while (*v == ' ') {
        v++;
    }
    return atoi(v);
}

/* ---------------- 收请求 ---------------- */
static void handle_conn(int fd)
{
    /* 收超时 100ms；总时限 2 秒 */
    struct timeval tv;
    tv.tv_sec = 0;
    tv.tv_usec = 100000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    int total = 0;
    int header_end = -1;
    int need = 0;                     /* ★4 Content-Length 算一次就能复用 */
    unsigned long deadline = millis() + 2000;

    while (total < (int)sizeof(s_rx) - 1) {
        int n = recv(fd, s_rx + total, sizeof(s_rx) - 1 - total, 0);
        if (n > 0) {
            total += n;
        }

        if (header_end < 0 && total >= 4) {
            for (int i = 3; i < total; i++) {
                if (s_rx[i - 3] == '\r' && s_rx[i - 2] == '\n' &&
                    s_rx[i - 1] == '\r' && s_rx[i] == '\n') {
                    header_end = i + 1;
                    need = header_int(s_rx, "Content-Length");
                    break;
                }
            }
        }

        if (header_end > 0 && total >= header_end + need) {
            break;                     /* 头 + 正文都收齐 */
        }

        if (n <= 0) {
            if (millis() > deadline) {
                break;                 /* 总时限到：有多少用多少 */
            }
            continue;                  /* 超时但还没到截止时间：继续等，不丢数据 */
        }
    }
    s_rx[total] = 0;

    /* 空请求（浏览器探活）直接关 */
    if (total < 8) {
        close(fd);
        return;
    }

    /* ★ 认证必须在解析请求行**之前**做：
       解析时会往请求行末尾写 0（字符串结束符），
       之后 strstr 找认证头就会在那个 0 处停下 —— 头永远找不到。 */
    if (!auth_check(s_rx)) {
        char hdr[200];
        int n = snprintf(hdr, sizeof(hdr),
            "HTTP/1.0 401 Unauthorized\r\n"
            "WWW-Authenticate: Basic realm=\"ESP32\"\r\n"
            "Content-Length: 0\r\nConnection: close\r\n\r\n");
        set_send_timeout(fd, 1000);
        send_all(fd, hdr, n);
        close(fd);
        return;
    }

    /* 解析请求行 */
    http_req_t req;
    memset(&req, 0, sizeof(req));
    req.fd = fd;

    char *sp = strchr(s_rx, ' ');
    if (sp == NULL) {
        close(fd);
        return;
    }
    int mlen = (int)(sp - s_rx);
    if (mlen > 7) {
        mlen = 7;
    }
    memcpy(req.method, s_rx, mlen);
    req.method[mlen] = 0;

    sp++;
    char *sp2 = strchr(sp, ' ');
    if (sp2 == NULL) {
        close(fd);
        return;
    }
    *sp2 = 0;
    char *q = strchr(sp, '?');
    if (q != NULL) {
        *q = 0;
        q++;
        strncpy(req.query, q, sizeof(req.query) - 1);
    }
    strncpy(req.path, sp, sizeof(req.path) - 1);

    /* 正文 */
    req.body = (header_end > 0) ? s_rx + header_end : NULL;
    req.body_len = (header_end > 0) ? (total - header_end) : 0;

    api_dispatch(&req);
    close(fd);
}

/* ---------------- 初始化与轮询 ---------------- */
void http_init(void)
{
    s_listen = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s_listen < 0) {
        printf("HTTP：建 socket 失败\n");
        return;
    }
    int one = 1;
    setsockopt(s_listen, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(HTTP_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(s_listen, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
        listen(s_listen, 2) != 0) {
        printf("HTTP：bind/listen 失败\n");
        close(s_listen);
        s_listen = -1;
        return;
    }

    /* ★ 必须非阻塞：accept 阻塞的话主循环会卡死在这里，
       看门狗 5 秒喂不上 → 板子反复重启（实测就栽在这） */
    int fl = fcntl(s_listen, F_GETFL, 0);
    fcntl(s_listen, F_SETFL, fl | O_NONBLOCK);

    printf("HTTP 服务器就绪：端口 %d（认证 %s）\n", HTTP_PORT,
           HTTP_AUTH_ENABLED ? "开" : "关");
}

void http_poll(void)
{
    if (s_listen < 0) {
        return;
    }
    int fd = accept(s_listen, NULL, NULL);
    if (fd < 0) {
        return;                  /* 没有新连接 */
    }
    handle_conn(fd);
}
