#include "ui.h"
#include "chinese_font_data.h"

#include "raylib.h"
#include <string.h>
#include <stdio.h>
#include <stdlib.h>

/* ---------- 版式常量 ---------- */
#define SCREEN_W       1280
#define SCREEN_H        720

#define BOX_X            60
#define BOX_Y           455
#define BOX_W          1160
#define BOX_H           205

#define TEXT_X           92
#define TEXT_Y          512
#define TEXT_W         1096
#define BODY_SIZE        27
#define NAME_SIZE        25
#define LINE_H           42

#define CHOICE_W        620
#define CHOICE_H         54
#define CHOICE_GAP       16
#define CHOICE_TOP      250

/* 对话框里正文最多画几行：BOX_Y + BOX_H - TEXT_Y - 底部留白，按 LINE_H 折算 */
#define BODY_ROWS         3

/* ---------- 配色 ---------- */
static const Color COL_BG_TOP    = {  14,  18,  26, 255 };
static const Color COL_BG_BOTTOM = {  22,  28,  38, 255 };
static const Color COL_BOX       = {   8,  11,  16, 214 };
static const Color COL_BOX_EDGE  = {  58,  70,  88, 255 };
static const Color COL_NAME      = { 226, 186, 118, 255 };
static const Color COL_BODY      = { 228, 231, 236, 255 };
static const Color COL_HINT      = { 110, 122, 138, 255 };
static const Color COL_CHOICE    = {  26,  32,  44, 235 };
static const Color COL_CHOICE_HI = {  52,  74,  84, 245 };
static const Color COL_CHOICE_ED = {  74,  92, 110, 255 };

/* 字体候选：按顺序试，用第一个能真正加载出来的。
   GAL_FONT 环境变量优先，其次是项目自带的 data/font.ttf，最后才去系统字体目录。
   早先只写死 C:/Windows/Fonts/simkai.ttf：换一台机器（精简版系统、非中文
   Windows、字体被优化掉）就静默变成满屏方块，stderr 里一句提示都没有。 */
static const char *FONT_CANDIDATES[] = {
    "data/font.ttf",
    "C:/Windows/Fonts/simkai.ttf",
    "C:/Windows/Fonts/simhei.ttf",
    "C:/Windows/Fonts/Deng.ttf",
    "C:/Windows/Fonts/msyh.ttc",
    "C:/Windows/Fonts/simsun.ttc",
};

static Font  g_font;
static int   g_font_ok;        /* g_font 是我们自己加载的，可以 Unload */

/* 打字机状态 */
static int   g_total;
static int   g_visible;
static float g_acc;
static char  g_speaker[40];
static char  g_text[MAX_TEXT];
static int page_start,page_end;

static Font load_font(int size, int *cps, int count, int *ok)
{
    *ok = 0;

    const char *env = getenv("GAL_FONT");
    const char *cands[8];
    int n = 0;
    if (env && *env) cands[n++] = env;
    for (int i = 0; i < (int)(sizeof(FONT_CANDIDATES) / sizeof(FONT_CANDIDATES[0])) && n < 8; i++)
        cands[n++] = FONT_CANDIDATES[i];

    int first_existing = -1;

    for (int i = 0; i < n; i++) {
        if (!FileExists(cands[i])) continue;
        if (first_existing < 0) first_existing = i;

        Font f = LoadFontEx(cands[i], size, cps, count);

        /* 加载失败时 raylib 会悄悄换成内置默认字体（没有中文），它的 baseSize 是 16，
           不等于我们要的字号——用这一点识别失败，然后继续试下一个。
           失败拿到的就是默认字体本身，不能 Unload。 */
        if (f.baseSize == size && f.texture.id != 0) {
            int index=GetGlyphIndex(f,0x4e2d);
            if (index<0 || index>=f.glyphCount || f.glyphs[index].value!=0x4e2d ||
                f.recs[index].width<=0) { UnloadFont(f); continue; }
            SetTextureFilter(f.texture, TEXTURE_FILTER_BILINEAR);
            *ok = 1;
            if (first_existing >= 0 && i != first_existing)
                fprintf(stderr, "字体 %s 加载失败，改用 %s\n", cands[first_existing], cands[i]);
            return f;
        }
    }

    fprintf(stderr,
            "没有可用的中文字体（依次试过 GAL_FONT、data/font.ttf 和系统字体目录），"
            "界面文字会显示成方块。\n"
            "请把一个中文 .ttf 放到 data/font.ttf，或用 GAL_FONT 指向字体文件。\n");
    return GetFontDefault();
}

void ui_init(void)
{
    g_font = load_font(BODY_SIZE, (int *)CHINESE_CODEPOINTS, CHINESE_CODEPOINT_COUNT, &g_font_ok);
}

void ui_shutdown(void)
{
    if (g_font_ok) UnloadFont(g_font);
}

/* 返回这一行之后的字节位置。正文和记录页共用真实字宽。 */
static const char *row_end(const char *s,float width,float size)
{
    const char *p=s;
    float used=0;
    while (*p) {
        char cp[5]={0};
        int len=utf8_seq_len(p);
        memcpy(cp,p,len);
        float w=ui_text_width(cp,size)+(p!=s?1:0);
        if (p!=s && used+w>width) break;
        used+=w;
        p+=len;
    }
    return p;
}

int ui_rows(const char *s,float width,float size)
{
    int rows=0;
    while (*s) { s=row_end(s,width,size); rows++; }
    return rows?rows:1;
}

static void begin_page(int start)
{
    page_start=start;
    const char *p=g_text+start;
    for (int i=0;i<BODY_ROWS && *p;i++) p=row_end(p,TEXT_W,BODY_SIZE);
    page_end=(int)(p-g_text);
    char tmp=g_text[page_end];
    g_text[page_end]=0;
    g_total=utf8_char_count(g_text+start);
    g_text[page_end]=tmp;
    g_visible=0;
    g_acc=0;
}

int ui_next_page(void)
{
    if (!g_text[page_end]) return 0;
    begin_page(page_end);
    return 1;
}

void ui_begin_line(const char *speaker,const char *text)
{
    utf8_copy(g_speaker,sizeof g_speaker,speaker?speaker:"");
    utf8_copy(g_text,sizeof g_text,text?text:"");
    begin_page(0);
}

void ui_tick(float dt, int fast)
{
    if (g_visible >= g_total) return;

    /* 30 字/秒；快进时直接全出 */
    if (fast) {
        g_visible = g_total;
        return;
    }

    g_acc += dt * 30.0f;
    while (g_acc >= 1.0f && g_visible < g_total) {
        g_acc -= 1.0f;
        g_visible++;
    }
}

int ui_is_done(void)
{
    return g_visible >= g_total;
}

void ui_finish(void)
{
    g_visible = g_total;
}

int ui_draw_wrapped_limited(const char *text,float x,float y,float max_w,
                            float fs,Color color,float line_h,int max_rows)
{
    char buf[MAX_TEXT+8];
    int row=0;
    while (*text) {
        const char *end=row_end(text,max_w,fs);
        int more=*end && max_rows>0 && row+1>=max_rows;
        if (more) end=row_end(text,max_w-ui_text_width("…",fs)-1,fs);
        size_t n=(size_t)(end-text);
        if (n>MAX_TEXT) break;
        memcpy(buf,text,n); buf[n]=0;
        if (more) strcat(buf,"…");
        ui_draw_text(buf,x,y+line_h*row++,fs,color);
        if (more) break;
        text=end;
    }
    return row?row:1;
}

int ui_draw_wrapped(const char *text, float x, float y, float max_w,
                    float fs, Color color, float line_h)
{
    return ui_draw_wrapped_limited(text, x, y, max_w, fs, color, line_h, 0);
}

void ui_draw(const Game *g)
{
    /* 背景：竖直渐变用两条实心矩形模拟，避免依赖 shader */
    DrawRectangleGradientV(0, 0, SCREEN_W, SCREEN_H, COL_BG_TOP, COL_BG_BOTTOM);

    /* 左上角标题 */
    DrawRectangle(60, 56, 4, 22, COL_NAME);
    DrawTextEx(g_font, "秋日回声", (Vector2){ 78, 54 }, 20, 1.0f, COL_NAME);

    /* 好感度 */
    char aff[64];
    snprintf(aff, sizeof(aff), "好感度 %d", g->affinity);
    DrawTextEx(g_font, aff, (Vector2){ SCREEN_W - 200, 56 }, 20, 1.0f, COL_HINT);

    /* 对话框 */
    Rectangle box = { BOX_X, BOX_Y, BOX_W, BOX_H };
    DrawRectangleRounded(box, 0.06f, 8, COL_BOX);
    DrawRectangleRoundedLines(box, 0.06f, 8, COL_BOX_EDGE);

    /* 说话人 */
    if (g_speaker[0]) {
        Vector2 sz = MeasureTextEx(g_font, g_speaker, NAME_SIZE, 1.0f);
        Rectangle name_bg = { TEXT_X - 14, BOX_Y - 34, sz.x + 40, 44 };
        DrawRectangleRounded(name_bg, 0.4f, 8, COL_BOX);
        DrawRectangleRoundedLines(name_bg, 0.4f, 8, COL_BOX_EDGE);
        DrawTextEx(g_font, g_speaker, (Vector2){ TEXT_X + 6, BOX_Y - 26 },
                   NAME_SIZE, 1.0f, COL_NAME);
    }

    /* 正文（按已显示码点截断，最多三行，超出的部分补省略号） */
    char shown[MAX_TEXT + 8];
    utf8_truncate(shown, (int)sizeof(shown), g_text+page_start, g_visible);
    if (shown[0])
        ui_draw_wrapped_limited(shown, TEXT_X, TEXT_Y, TEXT_W, BODY_SIZE,
                                COL_BODY, LINE_H, BODY_ROWS);

    /* 右下角提示 */
    const char *hint = NULL;
    if (g->waiting_choice)      hint = "选择一个选项";
    else if (g->finished)       hint = "本章结束 · Esc 回到标题";
    else if (ui_is_done())      hint = g_text[page_end] ? "点击翻页" : "点击继续";

    if (hint) {
        Vector2 sz = MeasureTextEx(g_font, hint, 19, 1.0f);
        DrawTextEx(g_font, hint, (Vector2){ BOX_X + BOX_W - sz.x - 28,
                                            BOX_Y + BOX_H - 38 }, 19, 1.0f, COL_HINT);
    }

    /* 左下角操作提示 */
    DrawTextEx(g_font, "Ctrl 快进   S 存档   L 读档   Tab 记录   Esc 标题",
               (Vector2){ 60, SCREEN_H - 44 }, 17, 1.0f, (Color){ 108, 120, 136, 255 });
}

Rectangle ui_choice_rect(int index, int total)
{
    float total_h = total * CHOICE_H + (total - 1) * CHOICE_GAP;
    float top = CHOICE_TOP - total_h * 0.5f + 60;
    Rectangle r = { (SCREEN_W - CHOICE_W) * 0.5f,
                    top + index * (CHOICE_H + CHOICE_GAP),
                    CHOICE_W, CHOICE_H };
    return r;
}

void ui_draw_choices(const Game *g, int hover_index)
{
    const Node *n = game_current_node(g);
    if (!n || !g->waiting_choice) return;

    for (int i = 0; i < n->choice_count; i++) {
        Rectangle r = ui_choice_rect(i, n->choice_count);
        int hover = (i == hover_index);

        DrawRectangleRounded(r, 0.45f, 10, hover ? COL_CHOICE_HI : COL_CHOICE);
        DrawRectangleRoundedLines(r, 0.45f, 10, hover ? COL_NAME : COL_CHOICE_ED);

        const char *txt = n->choices[i].text;
        float max_w = r.width - 48.0f;
        Vector2 sz = MeasureTextEx(g_font, txt, 24, 1.0f);

        if (sz.x <= max_w) {
            DrawTextEx(g_font, txt,
                       (Vector2){ r.x + (r.width - sz.x) * 0.5f,
                                  r.y + (r.height - sz.y) * 0.5f },
                       24, 1.0f, hover ? COL_NAME : COL_BODY);
        } else {
            /* 选项文字比按钮宽：截断并补省略号，别让字画到按钮外面去 */
            ui_draw_text_fit(txt, r.x + 24.0f, r.y + (r.height - sz.y) * 0.5f,
                             max_w, 24, hover ? COL_NAME : COL_BODY);
        }
    }
}

void ui_draw_text(const char *text, float x, float y, float size, Color color)
{
    DrawTextEx(g_font, text, (Vector2){ x, y }, size, 1.0f, color);
}

float ui_text_width(const char *text, float size)
{
    return MeasureTextEx(g_font, text, size, 1.0f).x;
}

/* 单行文本，超宽时按码点截断并补省略号 */
void ui_draw_text_fit(const char *text, float x, float y, float max_w,
                      float size, Color color)
{
    if (ui_text_width(text, size) <= max_w) {
        ui_draw_text(text, x, y, size, color);
        return;
    }

    char buf[MAX_TEXT + 8];
    int  bi = 0;
    const char *p = text;
    float ell = ui_text_width("…", size);

    while (*p) {
        int len = utf8_seq_len(p);
        if (bi + len >= (int)sizeof(buf) - 4) break;
        memcpy(buf + bi, p, (size_t)len);
        buf[bi + len] = '\0';
        if (ui_text_width(buf, size) + ell > max_w) break;
        bi += len;
        p += len;
    }
    snprintf(buf + bi, sizeof(buf) - (size_t)bi, "…");
    ui_draw_text(buf, x, y, size, color);
}
