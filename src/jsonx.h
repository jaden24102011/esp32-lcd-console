/* ==========================================================================
 * jsonx.h —— 极简 JSON 取值 + Base64 解码（给后台接口用）
 * ========================================================================== */
#ifndef FW_JSONX_H
#define FW_JSONX_H

#ifdef __cplusplus
extern "C" {
#endif
#include <stdint.h>

/* 找 "key" 后面的整数，找不到返回 def */
int json_int(const char *s, const char *key, int def);

/* 找 "key" 后面的布尔，找不到返回 def */
int json_bool(const char *s, const char *key, int def);

/* 找 "key" 后面的字符串（去掉引号），返回长度；找不到返回 0 */
int json_str(const char *s, const char *key, char *out, int cap);

/* 标准 Base64 解码，返回解码出的字节数；返回 -1 = 输出不够 */
int b64_decode(const char *in, int in_len, uint8_t *out, int out_cap);

#ifdef __cplusplus
}
#endif

#endif /* FW_JSONX_H */
