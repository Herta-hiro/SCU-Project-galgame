#ifndef UI_H
#define UI_H

#include "game.h"
#include "raylib.h"

void ui_init(void);
void ui_shutdown(void);

/* 打字机 */
void ui_begin_line(const char *speaker, const char *text);
void ui_tick(float dt, int fast);
int  ui_is_done(void);
void ui_finish(void);
int ui_next_page(void);
int ui_rows(const char *text,float width,float size);

/* 绘制 */
void ui_draw(const Game *g);
void ui_draw_choices(const Game *g, int hover_index);

/* 选项的屏幕矩形，供 main 做点击检测 */
Rectangle ui_choice_rect(int index, int total);

/* 卡通用的中文绘制接口，供 main / menu 使用 */
void  ui_draw_text(const char *text, float x, float y, float size, Color color);
float ui_text_width(const char *text, float size);

/* 单行文本，超宽时按码点截断并补省略号 */
void  ui_draw_text_fit(const char *text, float x, float y, float max_w,
                       float size, Color color);

/* 按码点折行绘制，返回占用的行数 */
int   ui_draw_wrapped(const char *text, float x, float y, float max_w,
                      float size, Color color, float line_h);
/* 同上，但最多画 max_rows 行（<=0 表示不限），超出部分截断并补省略号 */
int   ui_draw_wrapped_limited(const char *text, float x, float y, float max_w,
                              float size, Color color, float line_h, int max_rows);

#endif
