/* ==========================================================================
 * wifinet.cpp —— WiFi（从零新写）
 *
 * 从 /littlefs/wifi.json 读 {"ssid":"...","pwd":"..."} 并连接；
 * 文件不存在或连不上 → 开热点 ESP32-Setup。
 * 主循环每 5 秒查一次连接状态，掉了自动重连（老版只打印不重连）。
 * ========================================================================== */
#include "wifinet.h"
#include "config.h"

#include <stdio.h>
#include <string.h>

#include "WiFi.h"
#include "ESPmDNS.h"
#include "esp_wifi.h"
#include "esp_task_wdt.h"
#include "LittleFS.h"
#include "esp_timer.h"

static char s_ip[20] = "";
static int  s_ap_mode = 0;

/* 从 json 里抠出 "ssid" 引号里的内容 */
static int json_pick(const char *buf, const char *key, char *out, int cap)
{
    const char *p = strstr(buf, key);
    if (p == NULL) {
        return 0;
    }
    p = strchr(p, ':');
    if (p == NULL) {
        return 0;
    }
    while (*p && (*p == ':' || *p == ' ' || *p == '\t' || *p == '"')) {
        p++;
    }
    int n = 0;
    while (*p && *p != '"' && *p != ',' && n < cap - 1) {
        out[n++] = *p++;
    }
    out[n] = 0;
    return n;
}

static int load_wifi(char *ssid, char *pwd)
{
    FILE *f = fopen(WIFI_JSON_PATH, "r");
    if (f == NULL) {
        return 0;
    }
    char buf[200];
    int n = (int)fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (n <= 0) {
        return 0;
    }
    buf[n] = 0;
    if (!json_pick(buf, "ssid", ssid, 64) || ssid[0] == 0) {
        return 0;
    }
    json_pick(buf, "pwd", pwd, 64);
    return 1;
}

static void do_connect(void)
{
    char ssid[64] = "", pwd[64] = "";
    if (!load_wifi(ssid, pwd)) {
        printf("wifi.json 没有可用配置，开热点 %s\n", AP_SSID);
        WiFi.mode(WIFI_AP);
        WiFi.softAP(AP_SSID, AP_PASS);
        s_ap_mode = 1;
        snprintf(s_ip, sizeof(s_ip), "%s", WiFi.softAPIP().toString().c_str());
        printf("热点已开：%s / 密码 %s / IP %s\n", AP_SSID, AP_PASS, s_ip);
        return;
    }

    printf("连接 WiFi：%s …\n", ssid);
    WiFi.mode(WIFI_STA);
    WiFi.begin(ssid, pwd[0] ? pwd : NULL);

    /* 最多等 15 秒（等待期间要喂狗，否则看门狗以为主循环卡死了） */
    for (int i = 0; i < 30; i++) {
        esp_task_wdt_reset();
        if (WiFi.status() == WL_CONNECTED) {
            snprintf(s_ip, sizeof(s_ip), "%s",
                     WiFi.localIP().toString().c_str());
            s_ap_mode = 0;
            printf("WiFi 已连接：%s   IP %s\n", ssid, s_ip);

            /* 常连接模式：关掉 modem sleep，WiFi 一直保持在线不掉线 */
            esp_wifi_set_ps(WIFI_PS_NONE);

            /* ★ mDNS：连上 WiFi 后向局域网广播 jaden_esp32.local，
               以后网页直接开 http://jaden_esp32.local 就行，不用记 IP。
               每次重连都重启一下 responder，IP 变了也能跟上。 */
            MDNS.end();
            if (MDNS.begin("jaden_esp32")) {
                MDNS.addService("http", "tcp", 80);
                printf("mDNS 就绪：http://jaden_esp32.local\n");
            } else {
                printf("mDNS 启动失败\n");
            }
            return;
        }
        delay(500);
    }

    printf("WiFi 连不上（%d），开热点兜底\n", (int)WiFi.status());
    WiFi.disconnect(true);
    WiFi.mode(WIFI_AP);
    WiFi.softAP(AP_SSID, AP_PASS);
    s_ap_mode = 1;
    snprintf(s_ip, sizeof(s_ip), "%s", WiFi.softAPIP().toString().c_str());
}

void wifi_start(void)
{
    /* ★ 挂载文件系统：不挂的话 fopen("/wifi.json") 会失败，
       网页、字库、WiFi 配置全都读不到（实测就栽在这）。
       挂在根目录，路径写作 "/wifi.json" 即可。 */
    if (!LittleFS.begin(true)) {   /* 默认挂到 /littlefs */
        printf("✗ LittleFS 挂载失败\n");
    } else {
        printf("LittleFS 已挂载\n");
    }

    WiFi.persistent(false);
    do_connect();
}

void wifi_poll(void)
{
    static int64_t last = 0;
    int64_t now = esp_timer_get_time() / 1000;
    if (now - last < 5000) {
        return;
    }
    last = now;

    if (!s_ap_mode && WiFi.status() != WL_CONNECTED) {
        printf("WiFi 掉线，重连…\n");
        do_connect();
    }
}

int wifi_connected(void)
{
    return (s_ap_mode || WiFi.status() == WL_CONNECTED) ? 1 : 0;
}

const char *wifi_ip(void)
{
    return s_ip;
}
