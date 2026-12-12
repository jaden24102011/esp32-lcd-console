/* ==========================================================================
 * pages.h —— 文字内容：存储、分页渲染、跑马灯
 * ========================================================================== */
#ifndef FW_PAGES_H
#define FW_PAGES_H

#ifdef __cplusplus
extern "C" {
#endif
#include <stdint.h>

void pages_init(void);

/* 设置新文字：size_px 是页面上选的像素字号，内部换算成放大倍数 */
void pages_set_text(const char *utf8, uint32_t rgb, int size_px,
                    int scroll, int speed);
/* 把一段文字**追加**到已有内容后面（网页分块发超长文字用） */
void pages_append_text(const char *utf8);
/* 直接读 TF 卡上的任意 txt（比如用户拷进去的《简爱》）：换书 + 重建索引 */
int  pages_load_file(const char *path);

void pages_prev(void);
void pages_next(void);
void pages_goto(int p);
void pages_jump(int delta);   /* 相对跳页（长按跳 5 页用） */

int  pages_current(void);      /* 0 起 */
int  pages_total(void);
int  pages_has_text(void);

void pages_clear(void);        /* 清屏并清除文字 */
void pages_redraw(void);       /* 重画当前页（省电唤醒后恢复屏幕用） */

/* 主循环调用：跑马灯推进 */
void pages_animate(void);

#ifdef __cplusplus
}
#endif

#endif /* FW_PAGES_H */
