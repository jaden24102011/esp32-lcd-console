/* ==========================================================================
 * httpsrv.h —— HTTP 服务器（80 端口）
 * ========================================================================== */
#ifndef FW_HTTPSRV_H
#define FW_HTTPSRV_H

#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    int         fd;
    char        method[8];
    char        path[64];
    char        query[256];
    const char *body;
    int         body_len;
} http_req_t;

void http_init(void);
void http_poll(void);

void http_send_json(int fd, const char *json);
void http_send_code(int fd, int code, const char *reason);
void http_send_file(int fd, const char *path);   /* littlefs 里的文件 */

#ifdef __cplusplus
}
#endif

#endif /* FW_HTTPSRV_H */
