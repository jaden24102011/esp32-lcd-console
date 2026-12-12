/* ==========================================================================
 * pcpow.c —— 电脑远程开关机（从零新写）
 *
 *   开机：UDP 广播魔术包（6 个 0xFF + 重复 16 遍的 MAC），
 *        电脑关机时网卡仍会监听并唤醒整机。
 *   关机/重启/锁屏/取消：请求电脑上跑的 pc_agent.py（HTTP 8765）。
 *        电脑关着时没有任何程序在跑，收不到指令，
 *        所以这类操作只能让“开着的电脑自己执行”。
 *
 * 【本次整理改动】
 *   ★1 WOL 同时发 9 与 7 两个端口（不同网卡/路由器只认其中一个）。
 *   ★2 path 缓冲 96 → 128，并检查 snprintf 是否截断（令牌很长时不至于静默出错）。
 *   ★3 动作名→路径的 if 链改成查表，新增动作只改表。
 * ========================================================================== */
#include "pcpow.h"
#include "config.h"

#include <stdio.h>
#include <string.h>

#include "lwip/sockets.h"
#include "lwip/inet.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

/* ★1 WOL 目标端口：7（echo）与 9（discard）都能唤醒 */
static const int WOL_PORTS[] = { 9, 7 };

/* "90:2B:34:54:8A:C7" → 6 字节 */
static int parse_mac(const char *s, uint8_t mac[6])
{
    unsigned v[6];
    if (sscanf(s, "%2x:%2x:%2x:%2x:%2x:%2x",
               &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) {
        /* 也接受 - 分隔 */
        if (sscanf(s, "%2x-%2x-%2x-%2x-%2x-%2x",
                   &v[0], &v[1], &v[2], &v[3], &v[4], &v[5]) != 6) {
            return 0;
        }
    }
    for (int i = 0; i < 6; i++) {
        mac[i] = (uint8_t)v[i];
    }
    return 1;
}

int wol_send(const char *mac_str, const char *broadcast)
{
    uint8_t mac[6];
    if (!parse_mac(mac_str, mac)) {
        printf("WOL：MAC 格式不对：%s\n", mac_str);
        return 0;
    }

    uint8_t packet[6 + 16 * 6];
    memset(packet, 0xFF, 6);
    for (int i = 0; i < 16; i++) {
        memcpy(packet + 6 + i * 6, mac, 6);
    }

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        return 0;
    }
    int bcast = 1;
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &bcast, sizeof(bcast));

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_addr.s_addr =
        inet_addr(broadcast && *broadcast ? broadcast : "255.255.255.255");

    int ok = 0;
    for (int p = 0; p < (int)(sizeof(WOL_PORTS) / sizeof(WOL_PORTS[0])); p++) {
        dst.sin_port = htons((uint16_t)WOL_PORTS[p]);
        for (int i = 0; i < 3; i++) {
            if (sendto(sock, packet, sizeof(packet), 0,
                       (struct sockaddr *)&dst, sizeof(dst)) == (int)sizeof(packet)) {
                ok = 1;
            }
            vTaskDelay(pdMS_TO_TICKS(40));
        }
    }
    close(sock);

    printf("WOL：魔术包已发（MAC %s → %s）%s\n", mac_str,
           broadcast && *broadcast ? broadcast : "255.255.255.255",
           ok ? "✓" : "✗");
    return ok;
}

/* 带超时的 TCP 连接：最多等 1.5 秒（电脑防火墙对没开的端口静默丢包，
   不设超时的话 connect 会卡 20 秒，网页就卡死了） */
static int tcp_connect_timeout(const char *ip, int port, int *fd_out)
{
    int sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock < 0) {
        return 0;
    }

    int flags = fcntl(sock, F_GETFL, 0);
    fcntl(sock, F_SETFL, flags | O_NONBLOCK);

    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons((uint16_t)port);
    dst.sin_addr.s_addr = inet_addr(ip);

    int r = connect(sock, (struct sockaddr *)&dst, sizeof(dst));
    if (r != 0 && errno != EINPROGRESS) {
        close(sock);
        return 0;
    }

    fd_set wf;
    FD_ZERO(&wf);
    FD_SET(sock, &wf);
    struct timeval tv;
    tv.tv_sec = 1;
    tv.tv_usec = 500000;
    if (select(sock + 1, NULL, &wf, NULL, &tv) <= 0) {
        close(sock);
        return 0;                        /* 超时：电脑关着或代理没跑 */
    }

    int err = 0;
    socklen_t elen = sizeof(err);
    if (getsockopt(sock, SOL_SOCKET, SO_ERROR, &err, &elen) != 0 || err != 0) {
        close(sock);
        return 0;
    }

    fcntl(sock, F_SETFL, flags);
    *fd_out = sock;
    return 1;
}

/* ★3 动作表：新增动作只需加一行 */
typedef struct {
    const char *action;
    const char *fmt;        /* %s = 令牌；shutdown 额外用 %d 延时秒数 */
} pc_action_t;

static const pc_action_t PC_ACTIONS[] = {
    { "shutdown", "/shutdown?token=%s&delay=%d" },
    { "reboot",   "/reboot?token=%s" },
    { "lock",     "/lock?token=%s" },
    { "cancel",   "/cancel?token=%s" },
};

int pc_agent(const char *ip, int port, const char *action)
{
    const pc_action_t *hit = NULL;
    for (int i = 0; i < (int)(sizeof(PC_ACTIONS) / sizeof(PC_ACTIONS[0])); i++) {
        if (strcmp(PC_ACTIONS[i].action, action) == 0) {
            hit = &PC_ACTIONS[i];
            break;
        }
    }
    if (hit == NULL) {
        printf("PC：未知动作 %s\n", action);
        return 0;
    }

    /* ★2 缓冲加大 + 检查截断，不再静默出错 */
    char path[160];
    int plen;
    if (strstr(hit->fmt, "%d") != NULL) {
        plen = snprintf(path, sizeof(path), hit->fmt, PC_AGENT_TOKEN,
                        PC_SHUTDOWN_DELAY);
    } else {
        plen = snprintf(path, sizeof(path), hit->fmt, PC_AGENT_TOKEN);
    }
    if (plen <= 0 || plen >= (int)sizeof(path)) {
        printf("PC：请求路径过长，已丢莱\n");
        return 0;
    }

    int fd;
    if (!tcp_connect_timeout(ip, port, &fd)) {
        printf("PC：联系不上 %s:%d 的代理（%s）\n", ip, port, action);
        return 0;
    }

    char req[260];
    int rlen = snprintf(req, sizeof(req),
             "GET %s HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n",
             path, ip);
    if (rlen <= 0 || rlen >= (int)sizeof(req)) {
        close(fd);
        return 0;
    }

    struct timeval tv;
    tv.tv_sec = 1;
    tv.tv_usec = 500000;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    if (send(fd, req, rlen, 0) < 0) {
        close(fd);
        return 0;
    }

    char buf[256];
    int n = recv(fd, buf, sizeof(buf) - 1, 0);
    close(fd);
    if (n <= 0) {
        return 0;
    }
    buf[n] = 0;
    printf("PC：%s → %s:%d 代理应答 %s\n", action, ip, port,
           strstr(buf, "ok") != NULL ? "ok" : "no");
    return 1;
}
