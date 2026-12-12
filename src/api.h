/* ==========================================================================
 * api.h —— 管理后台的接口层
 * ========================================================================== */
#ifndef FW_API_H
#define FW_API_H

#ifdef __cplusplus
extern "C" {
#endif
#include "httpsrv.h"

void api_dispatch(http_req_t *req);

#ifdef __cplusplus
}
#endif

#endif /* FW_API_H */
