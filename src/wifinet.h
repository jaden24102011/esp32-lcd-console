/* ==========================================================================
 * wifinet.h —— WiFi 连接（读 /wifi.json，连不上就开热点）
 * ========================================================================== */
#ifndef FW_WIFINET_H
#define FW_WIFINET_H

#ifdef __cplusplus
extern "C" {
#endif
void wifi_start(void);
void wifi_poll(void);       /* 主循环调用：掉线自动重连 */

int  wifi_connected(void);
const char *wifi_ip(void);

#ifdef __cplusplus
}
#endif

#endif /* FW_WIFINET_H */
