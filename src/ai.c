#include "ai.h"
#include "game.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <pthread.h>

#if defined(_WIN32)
#include <direct.h>
#define MAKE_DIR(p) _mkdir(p)
#else
#include <sys/stat.h>
#define MAKE_DIR(p) mkdir(p, 0755)
#endif

#define API_URL   "https://api.deepseek.com/chat/completions"
#define CACHE_DIR "data/cache"

/* 拼好的 system prompt 与 JSON 转义缓冲。
   人设卡可以写到 1600 字节，转义后最坏情况按 4 倍留。 */
#define AI_SYSTEM_PLAIN  8192
#define AI_SYSTEM_ESC   20000
#define AI_USER_ESC      2400
#define AI_BODY_SIZE    24576

/* 缓存键：把提示词里所有会变的东西拼起来，最坏情况（全是换行要转义）也不超过这个数 */
#define AI_KEY_MAX      20480

/* 角色卡没写 offlineN 时的最后兜底。故意不带人名，
   只做“她没抬头、馆里很安静”这类中性动作，任何角色都能用。 */
static const char *OFFLINE_FALLBACK =
    "旁白：她把手里的书往自己那边收了收，没有抬头。\n"
    "旁白：馆里很安静，只有翻页声和笔尖摩擦纸面的声音。\n"
    "旁白：窗外的雨还没停。";

static char g_key[160];
static char g_model[64] = "deepseek-chat";

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int      g_state = AI_IDLE;
static char     g_reply[AI_REPLY_MAX];
static char     g_error[160];
static int      g_source;          /* 0=真实生成 1=缓存 2=离线兜底 */
static int      g_truncated;       /* 回复被截断过（太长），这种回复不写缓存 */
static pthread_t g_thread;
static int      g_thread_running;
static AiPrompt g_job;

/* ---------------- 配置 ---------------- */

static void load_config(void)
{
    const char *env = getenv("DEEPSEEK_API_KEY");
    if (env && *env) {
        snprintf(g_key, sizeof(g_key), "%s", env);
        return;
    }

    FILE *f = fopen("data/ai.conf", "r");
    if (!f) return;

    char line[320];
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';

        char *k = line;
        char *v = eq + 1;
        while (*k == ' ' || *k == '\t') k++;
        while (*v == ' ' || *v == '\t') v++;

        char *end = v + strlen(v);
        while (end > v && (end[-1] == '\n' || end[-1] == '\r' || end[-1] == ' ')) *--end = '\0';

        if (strcmp(k, "key") == 0)        snprintf(g_key, sizeof(g_key), "%s", v);
        else if (strcmp(k, "model") == 0) snprintf(g_model, sizeof(g_model), "%s", v);
    }
    fclose(f);
}

void ai_init(void)
{
    MAKE_DIR("data");
    MAKE_DIR(CACHE_DIR);
    load_config();
    g_state = AI_IDLE;
}

void ai_shutdown(void)
{
    if (g_thread_running) {
        pthread_join(g_thread, NULL);
        g_thread_running = 0;
    }
}

int  ai_is_configured(void) { return g_key[0] != '\0'; }
int  ai_state(void)         { return g_state; }
int  ai_from_cache(void)    { return g_source; }
int  ai_truncated(void)     { return g_truncated; }
const char *ai_reply(void)  { return g_reply; }

const char *ai_error(void)
{
    return g_error[0] ? g_error : "";
}

void ai_set_config(const char *api_key, const char *model)
{
    if (api_key) snprintf(g_key, sizeof(g_key), "%s", api_key);
    if (model)   snprintf(g_model, sizeof(g_model), "%s", model);
}

/* ---------------- JSON ---------------- */

static void json_escape(const char *s, char *out, int size)
{
    int i = 0;
    if (size <= 0) return;

    while (*s && i < size - 8) {
        unsigned char c = (unsigned char)*s;
        switch (c) {
            case '"':  out[i++] = '\\'; out[i++] = '"';  break;
            case '\\': out[i++] = '\\'; out[i++] = '\\'; break;
            case '\n': out[i++] = '\\'; out[i++] = 'n';  break;
            case '\r': out[i++] = '\\'; out[i++] = 'r';  break;
            case '\t': out[i++] = '\\'; out[i++] = 't';  break;
            default:
                if (c < 0x20) i += snprintf(out + i, (size_t)(size - i), "\\u%04x", c);
                else          out[i++] = (char)c;
        }
        s++;
    }
    out[i] = '\0';
}

int ai_build_request_json(const AiPrompt *p, char *out, int out_size)
{
    /* 提示词模板：人设 + 好感/阶段 + 已知信息 + 称呼 + 规则 + 阶段语气 + 格式。
       角色卡里的字段原样填进来，改人设不用动代码。 */
    char system_plain[AI_SYSTEM_PLAIN];
    snprintf(system_plain, sizeof(system_plain),
             "你扮演游戏女主「%s」。\n"
             "%s\n\n"
             "当前好感度：%d / 100\n"
             "当前阶段：%s\n"
             "当前场景：%s\n"
             "已知信息：%s\n"
             "玩家称呼你：%s\n"
             "你称呼玩家：%s\n\n"
             "行为规则：\n%s\n\n"
             "当前阶段语气：%s\n\n"
             "输出格式：每行严格写成「%s：内容」的格式，旁白行写成「旁白：内容」；"
             "一共 3 到 5 行；不要输出编号、解释、markdown 或任何额外说明。",
             p->character_name[0] ? p->character_name : "她",
             p->persona,
             p->affection,
             p->stage,
             p->scene,
             p->memory[0] ? p->memory : "（刚认识，还没有共同经历）",
             p->player_call[0] ? p->player_call : "你",
             p->her_call[0] ? p->her_call : "你",
             p->rules,
             p->stage_tone,
             p->character_name[0] ? p->character_name : "她");

    char sys_esc[AI_SYSTEM_ESC];
    char user_esc[AI_USER_ESC];
    json_escape(system_plain, sys_esc, (int)sizeof(sys_esc));
    json_escape(p->user_input, user_esc, (int)sizeof(user_esc));

    return snprintf(out, (size_t)out_size,
        "{\"model\":\"%s\",\"stream\":true,\"temperature\":1.0,"
        "\"messages\":[{\"role\":\"system\",\"content\":\"%s\"},"
        "{\"role\":\"user\",\"content\":\"%s\"}]}",
        g_model, sys_esc, user_esc);
}

/* ---------------- SSE ---------------- */

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return 0;
}

static int encode_utf8(unsigned int cp, char *out)
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    /* 4 字节：\uD83D\uDE00 这类代理对合成后的码点。
       早先没有这一支，cp >= 0x10000 会掉进 3 字节分支，编出非法 UTF-8。 */
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

/* 解析一行 SSE。
   返回 >0 表示取到增量文本，0 表示这行没有内容，
   AI_SSE_DONE 表示流结束，AI_SSE_TRUNCATED 表示这条增量太长没读完。 */
int ai_parse_sse_line(const char *line, char *delta, int delta_size)
{
    delta[0] = '\0';
    if (!line || delta_size < 2) return 0;

    while (*line == ' ' || *line == '\t') line++;
    if (strncmp(line, "data:", 5) != 0) return 0;

    line += 5;
    while (*line == ' ') line++;

    if (strncmp(line, "[DONE]", 6) == 0) return AI_SSE_DONE;

    const char *p = strstr(line, "\"content\":");
    if (!p) return 0;
    p += 10;
    while (*p == ' ') p++;
    if (*p != '"') return 0;
    p++;

    int i = 0;
    int truncated = 0;

    while (*p && *p != '"') {
        if (i >= delta_size - 4) { truncated = 1; break; }

        if (*p == '\\' && p[1]) {
            p++;
            switch (*p) {
                case 'n':  delta[i++] = '\n'; p++; break;
                case 't':  delta[i++] = '\t'; p++; break;
                case 'r':  delta[i++] = '\r'; p++; break;
                case '"':  delta[i++] = '"';  p++; break;
                case '\\': delta[i++] = '\\'; p++; break;
                case 'u': {
                    unsigned int cp = 0;
                    p++;
                    for (int k = 0; k < 4 && *p; k++) {
                        cp = cp * 16u + (unsigned int)hex_val(*p);
                        p++;
                    }
                    /* 代理对：\uD83D\uDE00 要合成一个码点再编码 */
                    if (cp >= 0xD800u && cp <= 0xDBFFu && p[0] == '\\' && p[1] == 'u') {
                        unsigned int lo = 0;
                        const char *q = p + 2;
                        int k;
                        for (k = 0; k < 4 && *q; k++) {
                            lo = lo * 16u + (unsigned int)hex_val(*q);
                            q++;
                        }
                        if (k == 4 && lo >= 0xDC00u && lo <= 0xDFFFu) {
                            cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                            p  = q;
                        }
                    }
                    /* 落单的代理项不是合法码点，直接丢掉，不往回复里写非法字节 */
                    if (cp >= 0xD800u && cp <= 0xDFFFu) break;
                    i += encode_utf8(cp, delta + i);
                    break;
                }
                default: delta[i++] = *p++; break;
            }
        } else {
            delta[i++] = *p++;
        }
    }

    if (truncated) {
        /* 上限是按字节卡的，可能正好卡在半个汉字中间：
           回退到最后一个完整码点的边界，别把孤立首字节留给后面的拼串和渲染。 */
        int end = i;
        while (end > 0 && ((unsigned char)delta[end - 1] & 0xC0) == 0x80) end--;
        if (end > 0) {
            unsigned char lead = (unsigned char)delta[end - 1];
            int need = (lead < 0x80)        ? 1 :
                       ((lead >> 5) == 0x06) ? 2 :
                       ((lead >> 4) == 0x0E) ? 3 :
                       ((lead >> 3) == 0x1E) ? 4 : 1;
            if (end - 1 + need > i) end--;      /* 这个码点没写完，整个丢掉 */
        }
        i = end;
    }

    delta[i] = '\0';
    return truncated ? AI_SSE_TRUNCATED : i;
}

/* 有的服务端不发 [DONE]，只在最后一条 data 里给 finish_reason。
   值为 null 之外的字符串才算正常结束（length 之类也算）。 */
static int has_finish_reason(const char *line)
{
    const char *p = strstr(line, "\"finish_reason\"");
    if (!p) return 0;
    p = strchr(p, ':');
    if (!p) return 0;
    p++;
    while (*p == ' ') p++;
    return *p == '"';
}

/* ---------------- 缓存 ---------------- */

static unsigned long long fnv1a64(const char *s)
{
    unsigned long long h = 1469598103934665603ull;
    while (*s) {
        h ^= (unsigned char)*s++;
        h *= 1099511628211ull;
    }
    return h;
}

/* 往 key 末尾接一个字段。换行、反斜杠、竖线先转义：
   key 本身不含换行，缓存文件的第一行就是完整的 key。
   竖线必须转义成 \| ，分隔符才认得出来——否则「a|b + c」和「a + b|c」
   会拼出同一个键。 */
static void key_append(char *key, int size, const char *field)
{
    int n = (int)strlen(key);
    for (const char *p = field; *p && n < size - 3; p++) {
        if (*p == '\n')      { key[n++] = '\\'; key[n++] = 'n';  }
        else if (*p == '\\') { key[n++] = '\\'; key[n++] = '\\'; }
        else if (*p == '|')  { key[n++] = '\\'; key[n++] = '|';  }
        else                  key[n++] = *p;
    }
    key[n] = '\0';
}

/* 字段分隔符：裸竖线。key 里只有这里会出现不转义的竖线。 */
static void key_sep(char *key, int size)
{
    int n = (int)strlen(key);
    if (n < size - 1) key[n++] = '|';
    key[n] = '\0';
}

/* 缓存键 = 提示词里所有会变的东西。
   早先只拼了人设、场景、阶段、玩家台词，于是改 rules、改阶段语气、改称呼、
   换一段“已知信息”都还在读旧缓存——作者最常改的恰好是这几项。 */
static void build_key(const AiPrompt *p, char *key, int size)
{
    char aff[16];
    snprintf(aff, sizeof(aff), "%d", p->affection);

    const char *fields[] = {
        g_model,
        p->character_id, p->character_name,
        p->persona, p->rules,
        p->scene, p->stage, p->stage_tone,
        p->player_call, p->her_call,
        p->memory, p->user_input,
        aff
    };

    key[0] = '\0';
    for (int i = 0; i < (int)(sizeof(fields) / sizeof(fields[0])); i++) {
        if (i > 0) key_sep(key, size);
        key_append(key, size, fields[i]);
    }
}

static void cache_path(const char *key, char *out, int size)
{
    snprintf(out, (size_t)size, CACHE_DIR "/%016llx.txt", fnv1a64(key));
}

/* 缓存文件格式：第一行是完整的 key，后面是回复正文。
   读的时候把 key 比一遍——哈希撞了也不会把别人的回复当成自己的。 */
static int cache_load(const AiPrompt *p, char *reply, int reply_size)
{
    char key[AI_KEY_MAX];
    char path[160];
    build_key(p, key, (int)sizeof(key));
    cache_path(key, path, (int)sizeof(path));

    FILE *f = fopen(path, "rb");
    if (!f) return 0;

    char buf[AI_KEY_MAX + AI_REPLY_MAX];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';

    char *nl = strchr(buf, '\n');
    if (!nl) return 0;                       /* 旧格式或损坏：当作没有缓存 */
    *nl = '\0';

    if (strcmp(buf, key) != 0) {
        fprintf(stderr, "缓存键冲突，已忽略 %s\n", path);
        return 0;
    }

    const char *body = nl + 1;
    if (!body[0]) return 0;

    snprintf(reply, (size_t)reply_size, "%s", body);
    return 1;
}

/* 先写临时文件再改名：进程中途被 kill 也不会留下半截缓存。 */
static void cache_store_at(const char *path, const char *key, const char *reply)
{
    char tmp[192];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);

    FILE *f = fopen(tmp, "wb");
    if (!f) return;
    fprintf(f, "%s\n", key);
    fwrite(reply, 1, strlen(reply), f);
    if (fclose(f) != 0) { remove(tmp); return; }

    remove(path);                            /* Windows 上 rename 不覆盖已存在的目标 */
    if (rename(tmp, path) != 0) remove(tmp);
}

/* ---------------- 请求 ---------------- */

/* key 会被写进头文件，一行一个头。含换行或控制字符就等于能注入别的头，直接拒绝。 */
static int key_is_safe(const char *key)
{
    for (const char *p = key; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (c < 0x20 || c == 0x7F) return 0;
    }
    return 1;
}

static void fail_request(const char *msg)
{
    pthread_mutex_lock(&g_lock);
    snprintf(g_error, sizeof(g_error), "%s", msg);
    g_state = AI_FAILED;
    pthread_mutex_unlock(&g_lock);
}

static void do_request(void)
{
    char body[AI_BODY_SIZE];
    ai_build_request_json(&g_job, body, (int)sizeof(body));

    if (!key_is_safe(g_key)) {
        fail_request("API key 里有换行或控制字符，已拒绝发送");
        return;
    }

    /* 密钥不进命令行：写进临时头文件，curl 用 -H @文件 读。
       命令行里只剩常量，配置文件里的怪字符也没机会被 cmd.exe 解释；
       请求体同样走文件，完整提示词不会出现在进程命令行里。 */
    const char *req_path = CACHE_DIR "/_req.json";
    const char *hdr_path = CACHE_DIR "/_req.headers";

    FILE *f = fopen(req_path, "wb");
    if (!f) {
        fail_request("无法写入临时请求文件");
        return;
    }
    fwrite(body, 1, strlen(body), f);
    fclose(f);

    f = fopen(hdr_path, "wb");
    if (!f) {
        remove(req_path);
        fail_request("无法写入临时头文件");
        return;
    }
    fprintf(f, "Content-Type: application/json\nAuthorization: Bearer %s\n", g_key);
    fclose(f);

    char cmd[1024];
    snprintf(cmd, sizeof(cmd),
        "curl -s -N --max-time 90 -X POST \"%s\" -H @%s -d @%s 2>nul",
        API_URL, hdr_path, req_path);

    FILE *pipe = _popen(cmd, "r");
    if (!pipe) {
        remove(hdr_path);
        remove(req_path);
        fail_request("无法启动 curl 子进程");
        return;
    }

    char line[3072];
    char reply[AI_REPLY_MAX];
    char err[160];
    int  got_done = 0, got_error = 0, truncated = 0;

    reply[0] = '\0';
    err[0]   = '\0';

    while (fgets(line, sizeof(line), pipe)) {
        char delta[AI_DELTA_MAX];
        int n = ai_parse_sse_line(line, delta, (int)sizeof(delta));

        if (n == AI_SSE_TRUNCATED) { truncated = 1; n = (int)strlen(delta); }

        if (n > 0) {
            size_t used = strlen(reply);
            if (used + (size_t)n < sizeof(reply) - 1) strcat(reply, delta);
            else truncated = 1;
        } else if (n == AI_SSE_DONE) {
            got_done = 1;
        } else if (n == 0) {
            if (strstr(line, "\"error\"")) {
                got_error = 1;
                snprintf(err, sizeof(err), "服务端返回错误");
            } else if (has_finish_reason(line)) {
                got_done = 1;
            }
        }
    }
    _pclose(pipe);

    /* 临时文件里带着完整提示词和密钥，用完即删 */
    remove(hdr_path);
    remove(req_path);

    /* 缓存键要在解锁前算好：解锁后主线程可能已经发起下一次请求，g_job 会被覆盖 */
    char key[AI_KEY_MAX];
    char path[160];
    int  want_cache = (!got_error && got_done && reply[0] && !truncated);

    key[0]  = '\0';
    path[0] = '\0';
    if (want_cache) {
        build_key(&g_job, key, (int)sizeof(key));
        cache_path(key, path, (int)sizeof(path));
    }

    pthread_mutex_lock(&g_lock);
    if (got_error) {
        snprintf(g_error, sizeof(g_error), "%s", err[0] ? err : "请求失败");
        g_state = AI_FAILED;
    } else if (!got_done) {
        /* 没等到结束标记就断了：半截台词不能当成功，更不能写进缓存 */
        snprintf(g_error, sizeof(g_error), "回复不完整（连接中断或超时）");
        g_state = AI_FAILED;
    } else if (!reply[0]) {
        snprintf(g_error, sizeof(g_error), "未收到有效内容");
        g_state = AI_FAILED;
    } else {
        snprintf(g_reply, sizeof(g_reply), "%s", reply);
        g_source    = 0;
        g_truncated = truncated;
        g_state     = AI_DONE;
    }
    pthread_mutex_unlock(&g_lock);

    if (truncated && !got_error && got_done)
        fprintf(stderr, "AI 回复超过 %d 字节或单条增量过长，已截断，不写缓存\n",
                AI_REPLY_MAX - 1);
    if (want_cache) cache_store_at(path, key, reply);
}

static void *worker(void *arg)
{
    (void)arg;
    do_request();
    return NULL;
}

int ai_request(const AiPrompt *p)
{
    pthread_mutex_lock(&g_lock);

    if (g_state == AI_BUSY) {
        pthread_mutex_unlock(&g_lock);
        return 0;
    }

    memcpy(&g_job, p, sizeof(AiPrompt));
    g_reply[0]     = '\0';
    g_error[0]     = '\0';
    g_source       = 0;
    g_truncated    = 0;

    /* 1. 先查缓存：同一份 prompt 生成过就直接复用 */
    if (cache_load(p, g_reply, (int)sizeof(g_reply))) {
        g_source = 1;
        g_state  = AI_DONE;
        pthread_mutex_unlock(&g_lock);
        return 1;
    }

    /* 2. 没配置 key：走离线兜底，流程照样能演示。
          优先用角色卡里按阶段写好的 offlineN 台词。 */
    if (!g_key[0]) {
        snprintf(g_reply, sizeof(g_reply), "%s",
                 p->offline[0] ? p->offline : OFFLINE_FALLBACK);
        g_source = 2;
        g_state  = AI_DONE;
        pthread_mutex_unlock(&g_lock);
        return 1;
    }

    /* 3. 真实请求，丢到后台线程 */
    g_state = AI_BUSY;
    if (pthread_create(&g_thread, NULL, worker, NULL) != 0) {
        snprintf(g_error, sizeof(g_error), "无法创建请求线程");
        g_state = AI_FAILED;
        pthread_mutex_unlock(&g_lock);
        return 0;
    }
    g_thread_running = 1;
    pthread_mutex_unlock(&g_lock);
    return 1;
}

void ai_poll(void)
{
    if (!g_thread_running) return;

    pthread_mutex_lock(&g_lock);
    int finished = (g_state != AI_BUSY);
    pthread_mutex_unlock(&g_lock);

    if (finished) {
        pthread_join(g_thread, NULL);
        g_thread_running = 0;
    }
}
