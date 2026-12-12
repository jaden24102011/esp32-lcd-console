/* ==========================================================================
 * sdcard.h —— TF 卡（MicroSD，SPI 模式）
 *
 *   挂载到 /sd，用来存文字（不限量 + 断电不丢）。
 * ========================================================================== */
#ifndef FW_SDCARD_H
#define FW_SDCARD_H

#ifdef __cplusplus
extern "C" {
#endif

void sd_init(void);

/* TF 卡是否可用（插着且挂载成功） */
int  sd_available(void);

#ifdef __cplusplus
}
#endif

#endif /* FW_SDCARD_H */
