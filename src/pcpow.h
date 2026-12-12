/* ==========================================================================
 * pcpow.h —— 电脑远程开关机
 * ========================================================================== */
#ifndef FW_PCPOW_H
#define FW_PCPOW_H

#ifdef __cplusplus
extern "C" {
#endif
/* 开机：向广播地址发 WOL 魔术包。mac 形如 "90:2B:34:54:8A:C7" */
int wol_send(const char *mac, const char *broadcast);

/* 关机/重启/锁屏/取消：请求电脑上的 pc_agent.py（HTTP）
   action: "shutdown" | "reboot" | "lock" | "cancel"
   返回 1=代理收到，0=联系不上 */
int pc_agent(const char *ip, int port, const char *action);

#ifdef __cplusplus
}
#endif

#endif /* FW_PCPOW_H */
