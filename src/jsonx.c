/* ==========================================================================
 * jsonx.c —— 极简 JSON 取值 + Base64 解码（从零新写）
 *
 * 不引入完整 JSON 解析器（省 flash、好审阅），只做后台需要的两件事：
 *   ① 按 key 从对象里取 int / bool / string
 *   ② Base64 解码（/api/image 与 /api/font、/api/fish 的图片、字库数据）
 * ========================================================================== */
#include "jsonx.h"

#include <string.h>

/* 跳到 key 后面的冒号+空白之后，返回那个位置；找不到返回 NULL */
static const char *find_val(const char *s, const char *key)
{
    const char *p = strstr(s, key);
    if (p == NULL) {
        return NULL;
    }
    p = strchr(p, ':');
    if (p == NULL) {
        return NULL;
    }
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') {
        p++;
    }
    return p;
}

int json_int(const char *s, const char *key, int def)
{
    const char *p = find_val(s, key);
    if (p == NULL) {
        return def;
    }
    int neg = 1;
    if (*p == '-') {
        neg = -1;
        p++;
    }
    int v = 0, any = 0;
    while (*p >= '0' && *p <= '9') {
        v = v * 10 + (*p - '0');
        p++;
        any = 1;
    }
    return any ? v * neg : def;
}

int json_bool(const char *s, const char *key, int def)
{
    const char *p = find_val(s, key);
    if (p == NULL) {
        return def;
    }
    if (strncmp(p, "true", 4) == 0) {
        return 1;
    }
    if (strncmp(p, "false", 5) == 0) {
        return 0;
    }
    return def;
}

/* 4 位十六进制转数值 */
static int hex4(const char *s)
{
    int v = 0;
    for (int i = 0; i < 4; i++) {
        char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') { v |= c - '0'; }
        else if (c >= 'a' && c <= 'f') { v |= c - 'a' + 10; }
        else if (c >= 'A' && c <= 'F') { v |= c - 'A' + 10; }
        else { return -1; }
    }
    return v;
}

/* 把码点按 UTF-8 写进 out（返回写入字节数） */
static int utf8_put(int cp, char *out, int cap)
{
    if (cp < 0x80) {
        if (cap < 1) { return 0; }
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        if (cap < 2) { return 0; }
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cap < 3) { return 0; }
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
}

int json_str(const char *s, const char *key, char *out, int cap)
{
    const char *p = find_val(s, key);
    if (p == NULL || *p != '"') {
        return 0;
    }
    p++;
    int n = 0;
    while (*p && *p != '"' && n < cap - 1) {
        if (*p == '\\' && p[1]) {
            p++;
            if (*p == 'u' && p[1] && p[2] && p[3] && p[4]) {
                /* \uXXXX：解码成 UTF-8（Python json.dumps 默认把中文转成这种） */
                int cp = hex4(p + 1);
                if (cp >= 0) {
                    int w = utf8_put(cp, out + n, cap - n - 1);
                    if (w == 0) {
                        break;
                    }
                    n += w;
                    p += 5;
                    continue;
                }
            }
            /* ★ 解码常见转义：\n \r \t \b \f \" \\ \/
               之前这里只“跳过反斜杠收下一字符”—— 把 \n 直接拷成字母 n，
               导致所有换行都变成了 n，书全乱套。 */
            switch (*p) {
            case 'n':  out[n++] = '\n'; break;
            case 'r':  out[n++] = '\r'; break;
            case 't':  out[n++] = '\t'; break;
            case 'b':  out[n++] = '\b'; break;
            case 'f':  out[n++] = '\f'; break;
            case '"':  out[n++] = '"';  break;
            case '\\': out[n++] = '\\'; break;
            case '/':  out[n++] = '/';  break;
            default:   out[n++] = *p;   break;
            }
            p++;
            continue;
        }
        out[n++] = *p++;
    }
    out[n] = 0;
    return n;
}

int b64_decode(const char *in, int in_len, uint8_t *out, int out_cap)
{
    static const char *T =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    int val = 0, bits = -8, olen = 0;

    for (int i = 0; i < in_len; i++) {
        char c = in[i];
        if (c == '=') {
            break;
        }
        const char *p = strchr(T, c);
        if (p == NULL) {
            continue;                /* 忽略换行等杂字符 */
        }
        val = (val << 6) | (int)(p - T);
        bits += 6;
        if (bits >= 0) {
            if (olen >= out_cap) {
                return -1;           /* 输出缓冲不够 */
            }
            out[olen++] = (uint8_t)((val >> bits) & 0xFF);
            bits -= 8;
        }
    }
    return olen;
}
