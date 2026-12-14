#ifndef GAME_H
#define GAME_H

/* 剧本与运行时状态的核心数据结构。
   设计原则：状态全部集中在一个 Game 结构体里，
   存档 = 把这个结构体的可持久化部分序列化，不做增量。 */

#define MAX_NODES    64
#define MAX_LINES    16
#define MAX_TEXT    512
#define MAX_CHOICES   4
#define MAX_ID       32
#define MAX_LOG     128

/* 一行台词。speaker 为空表示旁白。 */
typedef struct {
    char speaker[40];
    char text[MAX_TEXT];
} Line;

/* 一个分支选项。target 以 '@' 开头表示进入 AI 支线，
   格式 "@角色id:返回节点id"。

   剧本里一行最多五列：
     -> 选项文字|目标|玩家这句话|本分支场景|好感度增减
   后三列都可省略。第三、四列只对 AI 分支有意义：它们决定提示词里的
   “玩家说的那句话”和“当前场景”，不写就用角色卡里的默认值。 */
typedef struct {
    char text[80];
    char target[2 * MAX_ID + 1];
    char prompt[160];    /* 第三列：玩家这句话 */
    char scene[160];     /* 第四列：场景覆盖 */
    int  affinity;       /* 第五列：好感度增减，缺省 1（保持旧的 +1 行为） */
} Choice;

/* 剧本节点 = 若干连续台词 + 节点末的分支选项。 */
typedef struct {
    char   id[MAX_ID];
    Line   lines[MAX_LINES];
    int    line_count;
    Choice choices[MAX_CHOICES];
    int    choice_count;
} Node;

/* ============ 界面状态 ============ */

typedef enum {
    STATE_TITLE = 0,
    STATE_GAME,
    STATE_SAVE,
    STATE_LOAD,
    STATE_LOG
} GameState;

/* ============ 对话历史 ============ */

typedef struct {
    Line entries[MAX_LOG];
    int  count;
} LogBook;

/* ============ 存档 ============ */
/* 用 magic + version 做兼容性判断，字段逐个写入，
   不直接 fwrite 整个结构体，避免编译器对齐差异。 */

#define LEGACY_MAGIC  0x47414C31u   /* v1/v2 的原始字节为 1LAG */
#define SAVE_MAGIC    0x33434541u   /* AEC3，独立于多章节引擎的存档格式 */
#define SAVE_VERSION  3u
#define SAVE_SLOTS    3

typedef enum { SLOT_EMPTY, SLOT_OK, SLOT_CORRUPT, SLOT_UNSUPPORTED, SLOT_MISMATCH, SLOT_IO } SlotStatus;
typedef struct {
    int       exists;
    SlotStatus status;
    long long timestamp;      /* Unix 秒 */
    int       node_index;
    int       line_index;
    int       affinity;
    char      preview[96];    /* 存档时的台词，用于槽位列表展示 */
} SaveSlotInfo;

/* ============ 运行时 ============ */

typedef struct {
    /* 静态剧本 */
    Node nodes[MAX_NODES];
    int  node_count;

    /* 可存档状态 */
    int  node_index;
    int  line_index;
    int  affinity;
    int  read_bits[MAX_NODES];   /* 每节点一个 bitmask，标记该行是否读过 */

    /* 瞬时状态，不入档 */
    int  waiting_choice;
    int  finished;
    int  state;                  /* GameState */

    LogBook log;

    /* “已知信息”：玩家选过的话 + 她回过的句子，滚动保留最近若干条，
       每次请求 AI 支线时整段塞进提示词。不入档。 */
    char ai_memory[2048];

    /* AI 支线临时节点：生成结果放这里播放，播完跳 ai_return_index */
    Node ai_node;
    int  ai_active;
    int  ai_return_index;
} Game;

/* script.c */
int  script_load(Game *g, const char *path);
int  script_find(const Game *g, const char *id);
void game_enter_node(Game *g, const char *id);
void game_enter_index(Game *g, int index);
int  game_advance(Game *g);
const Node *game_current_node(const Game *g);
const Line *game_current_line(const Game *g);
void game_restart(Game *g);

/* AI 支线选项："@角色id:返回节点id" */
int  choice_is_ai(const Choice *c);
void choice_split_ai(const Choice *c, char *char_id, int char_size,
                     char *ret_id, int ret_size);

/* save.c */
int save_write(const Game *g, int slot);
int save_read(Game *g, int slot);
SlotStatus save_slot_info(const Game *g, int slot, SaveSlotInfo *info);
const char *save_status_text(SlotStatus status);
int parse_number(const char *s, int min, int max, int *out);

/* util.c */
/* 码点占的字节数；尾部不完整或非法序列按 1 算，调用方永远不会读过 NUL */
int  utf8_seq_len(const char *p);
int  utf8_char_count(const char *s);
int  utf8_truncate(char *dst, int dst_size, const char *src, int max_chars);
/* 整段复制，放不下时停在码点边界上，孤立的半个汉字丢掉 */
void utf8_copy(char *dst, int dst_size, const char *src);
void log_push(Game *g, const char *speaker, const char *text);

#endif
