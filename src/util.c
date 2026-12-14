#include "game.h"
#include <string.h>
#include <stdlib.h>
#include <errno.h>

int parse_number(const char *s, int min, int max, int *out)
{
    const char *p = s;
    if (*p == '+' || *p == '-') p++;
    if (*p < '0' || *p > '9') return 0;
    errno = 0;
    char *end;
    long n = strtol(s, &end, 10);
    if (errno || *end || n < min || n > max) return 0;
    *out = (int)n;
    return 1;
}

/* 返回 p 处一个码点占的字节数。
   和“只看首字节”的写法不同：这里会校验后面的续字节是否真的存在且是续字节，
   尾部被截断（半个汉字）或非法序列一律按 1 字节处理，
   这样调用方永远不会读过字符串结尾。 */
int utf8_seq_len(const char *p)
{
    unsigned char c = (unsigned char)*p;
    int need;

    if (c < 0x80) return 1;
    if (c < 0xc2 || c > 0xf4) return 1;
    if ((c >> 5) == 0x06)      need = 2;
    else if ((c >> 4) == 0x0E) need = 3;
    else if ((c >> 3) == 0x1E) need = 4;
    else                       return 1;

    for (int i = 1; i < need; i++) {
        unsigned char n = (unsigned char)p[i];
        if (n == '\0' || (n & 0xC0) != 0x80) return 1;
    }
    unsigned char b = (unsigned char)p[1];
    if ((c == 0xe0 && b < 0xa0) || (c == 0xed && b >= 0xa0) ||
        (c == 0xf0 && b < 0x90) || (c == 0xf4 && b >= 0x90)) return 1;
    return need;
}

/* 孤立字节：首字节声明了多字节序列，但后面的续字节不存在。 */
static int is_orphan(const char *p)
{
    return (unsigned char)*p >= 0x80 && utf8_seq_len(p) == 1;
}

/* 按码点计数，不是按字节。中文一字算一个。 */
int utf8_char_count(const char *s)
{
    int n = 0;
    while (*s) {
        s += utf8_seq_len(s);
        n++;
    }
    return n;
}

/* 把 src 的前 max_chars 个码点复制到 dst，保证不会切在字节中间。
   返回实际复制的码点数。打字机效果靠这个做，不能按字节截断。 */
int utf8_truncate(char *dst, int dst_size, const char *src, int max_chars)
{
    if (dst_size <= 0) return 0;
    int chars = 0;
    int pos = 0;

    while (*src && chars < max_chars) {
        if (is_orphan(src)) { src++; continue; }
        int len = utf8_seq_len(src);
        if (pos + len >= dst_size) break;
        memcpy(dst + pos, src, (size_t)len);
        pos += len;
        src += len;
        chars++;
    }
    dst[pos] = '\0';
    return chars;
}

/* 整段复制，放不下时停在码点边界上；孤立的半个汉字直接丢掉。
   解析剧本、角色卡、AI 回复时统一走这里，
   免得截断处留一个孤立首字节，后面再被谁当成一个字符去读。 */
void utf8_copy(char *dst, int dst_size, const char *src)
{
    if (dst_size <= 0) return;

    int pos = 0;
    while (*src) {
        if (is_orphan(src)) { src++; continue; }

        int len = utf8_seq_len(src);
        if (pos + len >= dst_size) break;
        memcpy(dst + pos, src, (size_t)len);
        pos += len;
        src += len;
    }
    dst[pos] = '\0';
}

/* 追加一条对话历史。满了就整体前移一格丢掉最旧的，
   MAX_LOG 只有 128，一次 memmove 约 70KB，每行只做一次，可以接受。 */
void log_push(Game *g, const char *speaker, const char *text)
{
    if (g->log.count >= MAX_LOG) {
        memmove(&g->log.entries[0], &g->log.entries[1],
                sizeof(Line) * (size_t)(MAX_LOG - 1));
        g->log.count = MAX_LOG - 1;
    }

    Line *ln = &g->log.entries[g->log.count++];
    utf8_copy(ln->speaker, (int)sizeof(ln->speaker), speaker ? speaker : "");
    utf8_copy(ln->text,    (int)sizeof(ln->text),    text    ? text    : "");
}
