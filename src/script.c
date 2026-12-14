#include "game.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

/* 剧本格式（UTF-8，扩展名 .gal）
 *
 *   :: 节点id                 开一个新节点
 *   说话人|台词                一行台词
 *   |台词                     旁白（说话人为空）
 *   -> 选项文字|目标节点id      节点末的分支选项
 *   # 注释
 *
 * 台词里不允许出现半角竖线，需要时用全角｜。
 */

static void rtrim(char *s)
{
    int n = (int)strlen(s);
    while (n > 0 && (s[n - 1] == ' ' || s[n - 1] == '\t' ||
                     s[n - 1] == '\r' || s[n - 1] == '\n'))
        s[--n] = '\0';
}

static char *ltrim(char *s)
{
    while (*s == ' ' || *s == '\t') s++;
    return s;
}

static void copy_str(char *dst, int size, const char *src)
{
    /* 统一走 util.c 的 utf8_copy：放不下的半个汉字不拷，
       尾部永远落在码点边界上，不会留一个孤立首字节给后面的人踩。 */
    utf8_copy(dst, size, src);
}

int script_load(Game *g, const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return 0;

    memset(g, 0, sizeof(*g));

    char   buf[MAX_TEXT + 128];
    int    cur = -1;          /* 当前正在写入的节点下标 */
    int    first = 1;
    int    line_no = 0;

    const char *error = NULL;
#define REJECT(msg) do { error = (msg); goto invalid; } while (0)
    while (fgets(buf, (int)sizeof(buf), f)) {
        line_no++;

        /* 超长行：fgets 只读到一半，余下的部分会被下一次 fgets 当成一条新记录，
           一条旁白就可能凭空多出一个选项。这里把余下的部分读完，整行丢弃。
           （校验器会按同样的阈值报错，正常不会走到这里。） */
        size_t len = strlen(buf);
        if (len > 0 && buf[len - 1] != '\n' && !feof(f)) {
            int c;
            while ((c = fgetc(f)) != EOF && c != '\n') { }
            fprintf(stderr, "剧本 %s 第 %d 行超过 %d 字节，整行已丢弃\n",
                    path, line_no, (int)sizeof(buf) - 1);
            first = 0;
            continue;
        }

        /* 跳过 UTF-8 BOM */
        char *line = buf;
        if (first) {
            unsigned char *u = (unsigned char *)line;
            if (u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) line += 3;
            first = 0;
        }

        line = ltrim(line);
        rtrim(line);

        if (line[0] == '\0' || line[0] == '#') continue;

        /* :: 节点 */
        if (line[0] == ':' && line[1] == ':') {
            if (g->node_count >= MAX_NODES) REJECT("节点超过上限");
            char *id = ltrim(line + 2);
            if (!*id || strlen(id) >= MAX_ID || script_find(g,id)>=0) REJECT("节点 id 为空、过长或重复");
            cur = g->node_count++;
            memset(&g->nodes[cur], 0, sizeof(Node));
            copy_str(g->nodes[cur].id, MAX_ID, ltrim(line + 2));
            continue;
        }

        if (cur < 0) REJECT("首个节点之前有内容");

        /* -> 选项：最多五列，后三列可省略 */
        if (line[0] == '-' && line[1] == '>') {
            char *body = ltrim(line + 2);
            if (g->nodes[cur].choice_count >= MAX_CHOICES) REJECT("选项超过上限");

            char *field[5] = { 0 };
            int   nf = 0;
            field[nf++] = body;

            char *p = body;
            while (nf < 5) {
                char *bar = strchr(p, '|');
                if (!bar) break;
                *bar = '\0';
                p = bar + 1;
                field[nf++] = p;
            }
            if (nf < 2 || strchr(p, '|')) REJECT("选项列数错误");
            for (int k=0;k<nf;k++) { field[k]=ltrim(field[k]); rtrim(field[k]); }
            if (!*field[0] || !*field[1]) REJECT("选项文字和目标不能为空");
            if (*field[1]!='@' && nf==4 && *field[3]) REJECT("普通选项好感度应写第五列，例如 文字|目标|台词||+2");

            Choice *c = &g->nodes[cur].choices[g->nodes[cur].choice_count++];
            if (strlen(field[0])>=sizeof(c->text) || strlen(field[1])>=sizeof(c->target) ||
                (field[2] && strlen(field[2])>=sizeof(c->prompt)) ||
                (field[3] && strlen(field[3])>=sizeof(c->scene))) REJECT("选项字段过长");
            if (field[1][0]=='@') {
                const char *id=field[1]+1, *sep=strchr(id, ':');
                size_t n=sep ? (size_t)(sep-id) : strlen(id);
                if (!n || n>=MAX_ID || (sep && (!sep[1] || strlen(sep+1)>=MAX_ID))) REJECT("AI 角色或返回节点无效");
            } else if (strlen(field[1]) >= MAX_ID) REJECT("目标过长");
            copy_str(c->text, (int)sizeof(c->text), field[0]);
            copy_str(c->target, sizeof(c->target), field[1]);
            if (field[2]) copy_str(c->prompt, (int)sizeof(c->prompt), field[2]);
            if (field[3]) copy_str(c->scene,  (int)sizeof(c->scene),  field[3]);
            c->affinity = 1;
            if (field[4] && !parse_number(field[4], -100, 100, &c->affinity)) REJECT("好感增量应为 -100 到 100 的整数");

            rtrim(c->text);
            rtrim(c->target);
            rtrim(c->prompt);
            rtrim(c->scene);
            continue;
        }

        /* 台词或旁白 */
        if (g->nodes[cur].line_count >= MAX_LINES) REJECT("台词行数超过上限");

        char *bar = strchr(line, '|');
        Line *ln = &g->nodes[cur].lines[g->nodes[cur].line_count++];

        if ((bar && (size_t)(bar-line)>=sizeof(ln->speaker)) ||
            strlen(bar ? ltrim(bar+1) : line)>=MAX_TEXT) REJECT("说话人或台词过长");
        if (bar) {
            *bar = '\0';
            copy_str(ln->speaker, (int)sizeof(ln->speaker), line);
            copy_str(ln->text, MAX_TEXT, ltrim(bar + 1));
        } else {
            ln->speaker[0] = '\0';
            copy_str(ln->text, MAX_TEXT, line);
        }
    }

    if (ferror(f)) REJECT("剧本读取失败");
    for (int i=0; i<g->node_count; i++) {
        Node *node=&g->nodes[i];
        for (int j=0;j<node->choice_count;j++) {
            Choice *c=&node->choices[j];
            const char *id=c->target;
            if (choice_is_ai(c)) {
                id=strchr(id, ':');
                if (!id) continue;
                id++;
            }
            if (script_find(g,id)<0) {
                fprintf(stderr,"%s 节点 %s 选项 %d 找不到 %s\n",path,node->id,j+1,id);
                fclose(f); return 0;
            }
        }
    }
    fclose(f);
    return g->node_count > 0;
invalid:
    fprintf(stderr,"%s:%d %s\n",path,line_no,error);
    fclose(f);
    return 0;
#undef REJECT
}

int script_find(const Game *g, const char *id)
{
    for (int i = 0; i < g->node_count; i++)
        if (strcmp(g->nodes[i].id, id) == 0) return i;
    return -1;
}

void game_enter_index(Game *g, int index)
{
    if (index < 0 || index >= g->node_count) return;
    g->node_index = index;
    g->line_index = 0;
    g->waiting_choice = 0;
    g->finished = 0;
}

void game_enter_node(Game *g, const char *id)
{
    int idx = script_find(g, id);
    if (idx >= 0) game_enter_index(g, idx);
}

const Node *game_current_node(const Game *g)
{
    /* AI 支线播放期间，当前节点是临时节点，不在 nodes 数组里 */
    if (g->ai_active) return &g->ai_node;
    if (g->node_index < 0 || g->node_index >= g->node_count) return NULL;
    return &g->nodes[g->node_index];
}

const Line *game_current_line(const Game *g)
{
    const Node *n = game_current_node(g);
    if (!n || g->line_index < 0 || g->line_index >= n->line_count) return NULL;
    return &n->lines[g->line_index];
}

/* 推进一行。返回 0 表示停在当前行（已到末尾/等待选择），1 表示前进了一行。 */
int game_advance(Game *g)
{
    const Node *n = game_current_node(g);
    if (!n) return 0;

    if (g->line_index + 1 < n->line_count) {
        g->line_index++;
        return 1;
    }

    if (n->choice_count > 0) {
        g->waiting_choice = 1;
        return 0;
    }

    g->finished = 1;
    return 0;
}

/* 回到起点：节点、好感度、已读位、历史全部重置 */
void game_restart(Game *g)
{
    g->node_index     = 0;
    g->line_index     = 0;
    g->affinity       = 0;
    g->waiting_choice = 0;
    g->finished       = 0;
    g->ai_active      = 0;
    g->ai_return_index = -1;
    g->log.count      = 0;
    g->ai_memory[0]   = '\0';
    memset(g->read_bits, 0, sizeof(g->read_bits));
}

int choice_is_ai(const Choice *c)
{
    return c && c->target[0] == '@';
}

/* 把 "@linxia:after_talk" 拆成角色 id 和返回节点 id。
   没写冒号时返回节点留空，由调用方决定默认值。 */
void choice_split_ai(const Choice *c, char *char_id, int char_size,
                     char *ret_id, int ret_size)
{
    char_id[0] = '\0';
    ret_id[0]  = '\0';
    if (!choice_is_ai(c)) return;

    const char *p = c->target + 1;
    const char *colon = strchr(p, ':');

    if (colon) {
        int n = (int)(colon - p);
        if (n >= char_size) n = char_size - 1;
        memcpy(char_id, p, (size_t)n);
        char_id[n] = '\0';
        copy_str(ret_id, ret_size, colon + 1);
    } else {
        copy_str(char_id, char_size, p);
    }
}
