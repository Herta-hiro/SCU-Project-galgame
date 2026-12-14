#include "game.h"
#include "ui.h"
#include "menu.h"
#include "ai.h"
#include "character.h"

#include "raylib.h"
#include "rlgl.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#define SCREEN_W 1280
#define SCREEN_H  720

/* Windows 在缩放 125%/150% 的屏幕上会对未声明 DPI 感知的进程做虚拟化：
   我们建 1280x720 的窗口，系统却给一个 1920x1080 的后备缓冲，
   raylib 仍按 1280x720 设置 viewport，结果画面只铺在左下角。
   进程的 DPI 感知级别只能设置一次，这里抢先声明为“不感知”，
   raylib 内部再想设置会失败。代价是 Windows 会拉伸窗口内容，高缩放下字略糊。 */
#if defined(_WIN32)
void set_dpi_mode(void);
#endif

static Game  g_game;
static int   g_line_was_read;
static float g_skip_timer;
static char  g_toast[64];
static float g_toast_timer;
static int   g_prev_state = STATE_TITLE;
static int   g_ai_pending;
static int   g_quit;          /* 用户主动退出，与剧本“本章结束”区分开 */

static void toast(const char *msg)
{
    utf8_copy(g_toast,sizeof g_toast,msg);
    g_toast_timer = 1.8f;
}

static void fix_hidpi_viewport(void)
{
    Vector2 s = GetWindowScaleDPI();
    if (s.x <= 1.01f && s.y <= 1.01f) return;

    int fw = (int)(GetScreenWidth() * s.x);
    int fh = (int)(GetScreenHeight() * s.y);

    rlViewport(0, 0, fw, fh);

    Matrix proj = { 0 };
    proj.m0  =  2.0f / (float)SCREEN_W;
    proj.m5  = -2.0f / (float)SCREEN_H;
    proj.m10 = -1.0f;
    proj.m12 = -1.0f;
    proj.m13 =  1.0f;
    proj.m15 =  1.0f;
    rlSetMatrixProjection(proj);

    Matrix ident = { 1,0,0,0, 0,1,0,0, 0,0,1,0, 0,0,0,1 };
    rlSetMatrixModelview(ident);
}

/* ---------------- 行的生命周期 ---------------- */

static void mark_read(Game *g)
{
    if (g->ai_active) return;              /* AI 临时节点不参与已读统计 */
    if (g->node_index < 0 || g->node_index >= MAX_NODES) return;
    if (g->line_index < 0 || g->line_index >= 31) return;
    g->read_bits[g->node_index] |= (1 << g->line_index);
}

static int is_read(const Game *g)
{
    if (g->ai_active) return 0;
    if (g->node_index < 0 || g->node_index >= MAX_NODES) return 0;
    if (g->line_index < 0 || g->line_index >= 31) return 0;
    return (g->read_bits[g->node_index] >> g->line_index) & 1;
}

static void start_line(Game *g)
{
    g_line_was_read = is_read(g);

    const Line *ln = game_current_line(g);
    if (ln) {
        ui_begin_line(ln->speaker, ln->text);
        log_push(g, ln->speaker, ln->text);
    } else {
        ui_begin_line("", "");
    }


    g_skip_timer = 0.0f;
}

/* ---------------- AI 支线 ---------------- */

static char active_name[40];

/* 把一句对话塞进“已知信息”，只保留最近若干条，满一行丢一行。 */
static void memory_push(Game *g, const char *who, const char *what)
{
    if (!what || !*what) return;

    char entry[640];
    snprintf(entry, sizeof(entry), "%s：%s\n", who, what);

    while (g->ai_memory[0] &&
           strlen(g->ai_memory) + strlen(entry) >= sizeof(g->ai_memory)) {
        char *nl = strchr(g->ai_memory, '\n');
        if (!nl) { g->ai_memory[0] = '\0'; break; }
        memmove(g->ai_memory, nl + 1, strlen(nl + 1) + 1);
    }
    if (strlen(g->ai_memory) + strlen(entry) >= sizeof(g->ai_memory)) return;

    strcat(g->ai_memory, entry);
}

static void fill_ai_prompt(Game *g, const Choice *c, const char *char_id, AiPrompt *pp)
{
    AiPrompt *p = pp;
    memset(p, 0, sizeof(*p));

    /* 人设从角色卡取；卡缺失时用内置默认卡，不会崩 */
    const CharacterCard *card = character_find(char_id);
    if (!card) card = character_default();

    int stage = character_stage_of(g->affinity);

    snprintf(p->character_id,   sizeof(p->character_id),   "%s", card->id[0] ? card->id : char_id);
    snprintf(p->character_name, sizeof(p->character_name), "%s", card->name);
    snprintf(p->persona,        sizeof(p->persona),        "%s", card->persona);
    snprintf(p->rules,          sizeof(p->rules),          "%s", card->rules);
    snprintf(p->scene,          sizeof(p->scene),          "%s",
             (c && c->scene[0])  ? c->scene  : card->scene);
    snprintf(p->user_input,     sizeof(p->user_input),     "%s",
             (c && c->prompt[0]) ? c->prompt : card->line);
    snprintf(p->player_call,    sizeof(p->player_call),    "%s",
             card->player_call[0] ? card->player_call : "你");
    snprintf(p->her_call,       sizeof(p->her_call),       "%s",
             card->her_call[0] ? card->her_call : "你");
    snprintf(p->stage,          sizeof(p->stage),          "%s", character_stage_name(stage));
    snprintf(p->stage_tone,     sizeof(p->stage_tone),     "%s", card->stage_tone[stage]);
    /* 按码点截断，避免把汉字切一半塞进 JSON */
    utf8_copy(p->memory, sizeof p->memory, g->ai_memory);

    const Node *node=game_current_node(g);
    int choice=0;
    for (int i=0;node && i<node->choice_count;i++)
        if (c==&node->choices[i]) choice=i+1;
    const char *offline=character_offline(card,node?node->id:"",choice,stage);
    utf8_copy(p->offline,sizeof p->offline,offline);

    p->affection = g->affinity;
}

static int begin_ai_branch(Game *g, const Choice *c, const char *char_id, const char *ret_id)
{
    AiPrompt p;
    fill_ai_prompt(g, c, char_id, &p);   /* 用推送前的“已知信息”拼提示词 */

    if (!ai_request(&p)) {
        toast(ai_state()==AI_BUSY?"上一个回复还在生成，请稍等":ai_error());
        return 0;
    }
    utf8_copy(active_name,sizeof active_name,p.character_name);

    /* 玩家这句也记进“已知信息”，下一轮生成能接上 */
    memory_push(g, "玩家", p.user_input);

    g->ai_return_index = script_find(g, ret_id);
    if (g->ai_return_index < 0) g->ai_return_index = g->node_index;

    g->ai_active = 0;
    g_ai_pending = 1;
    return 1;
}

static void finish_ai_branch(Game *g)
{
    memset(&g->ai_node, 0, sizeof(Node));
    snprintf(g->ai_node.id, sizeof(g->ai_node.id), "__ai");
    ai_parse_reply(ai_reply(),active_name,ai_from_cache()!=2,&g->ai_node);

    if (g->ai_node.line_count == 0) {
        g_ai_pending = 0;
        toast("生成内容为空，已跳过");
        game_enter_index(g, g->ai_return_index);
        start_line(g);
        return;
    }

    g_ai_pending  = 0;
    g->ai_active  = 1;
    g->line_index = 0;
    g->waiting_choice = 0;
    g->finished   = 0;

    /* 她第一句也进“已知信息”，下一轮能记住刚才说过什么 */
    memory_push(g, g->ai_node.lines[0].speaker[0] ? g->ai_node.lines[0].speaker : "旁白",
                g->ai_node.lines[0].text);

    start_line(g);

    if (*ai_error())                    toast(ai_error());
    else if (ai_from_cache() == 2)      toast("离线模式 · 未配置 API key");
    else if (ai_from_cache() == 1)      toast("读取缓存");
}

/* ---------------- 推进 ---------------- */

static void advance_game(Game *g)
{
    if (ui_next_page()) return;
    mark_read(g);
    if (g->ai_active) {
        if (g->line_index + 1 < g->ai_node.line_count) {
            g->line_index++;
            start_line(g);
        } else {
            g->ai_active = 0;
            game_enter_index(g, g->ai_return_index);
            start_line(g);
        }
        return;
    }

    if (game_advance(g)) start_line(g);
}

static void handle_choice(Game *g)
{
    const Node *n = game_current_node(g);
    if (!n || !g->waiting_choice) return;

    Vector2 m = GetMousePosition();
    for (int i = 0; i < n->choice_count; i++) {
        if (!CheckCollisionPointRec(m, ui_choice_rect(i, n->choice_count))) continue;
        if (!IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) return;

        if (choice_is_ai(&n->choices[i])) {
            char cid[MAX_ID], rid[MAX_ID];
            choice_split_ai(&n->choices[i], cid, MAX_ID, rid, MAX_ID);

            /* 先问能不能发，再动好感度：发不出去就不该白加 */
            if (ai_state() == AI_BUSY) {
                toast("上一个回复还在生成，请稍等");
                return;
            }

            int previous=g->affinity;
            g->affinity += n->choices[i].affinity;
            if (g->affinity < 0)   g->affinity = 0;
            if (g->affinity > 100) g->affinity = 100;
            if (!begin_ai_branch(g, &n->choices[i], cid, rid)) g->affinity=previous;
            return;
        }

        int idx = script_find(g, n->choices[i].target);
        if (idx >= 0) {
            memory_push(g, "玩家", n->choices[i].prompt[0] ? n->choices[i].prompt
                                                           : n->choices[i].text);
            g->affinity += n->choices[i].affinity;
            if (g->affinity < 0)   g->affinity = 0;
            if (g->affinity > 100) g->affinity = 100;
            game_enter_index(g, idx);
            start_line(g);
        }
        return;
    }
}

static int hovered_choice(Game *g)
{
    const Node *n = game_current_node(g);
    if (!n || !g->waiting_choice) return -1;
    Vector2 m = GetMousePosition();
    for (int i = 0; i < n->choice_count; i++)
        if (CheckCollisionPointRec(m, ui_choice_rect(i, n->choice_count))) return i;
    return -1;
}

/* ---------------- 各状态的输入 ---------------- */

static void update_title(void)
{
    int act = menu_update_title();
    switch (act) {
        case TITLE_NEW:
            g_ai_pending = 0;              /* 上一局的请求不该跟到新开的一局 */
            game_restart(&g_game);
            g_game.state = STATE_GAME;
            start_line(&g_game);
            break;
        case TITLE_CONTINUE:
            g_prev_state = STATE_TITLE;
            g_game.state = STATE_LOAD;
            break;
        case TITLE_QUIT:
            g_quit = 1;
            break;
        default: break;
    }
}

static int pending_overwrite=-1;
static void update_slots(void)
{
    int act = menu_update_slots();
    int saving = (g_game.state == STATE_SAVE);

    if (act == SLOT_CLOSE) {
        pending_overwrite=-1;
        g_game.state = g_prev_state;
        return;
    }
    if (act < 0 || act >= SAVE_SLOTS) return;

    if (saving) {
        SaveSlotInfo info;
        SlotStatus status=save_slot_info(&g_game,act,&info);
        if (status==SLOT_IO) { toast(save_status_text(status)); return; }
        if (status!=SLOT_EMPTY && pending_overwrite!=act) {
            pending_overwrite=act;
            toast("再次选择同一槽位确认覆盖，Esc 取消");
            return;
        }
        pending_overwrite=-1;
        if (!save_write(&g_game,act)) { toast("存档失败"); return; }
        menu_refresh_slots(&g_game);
        toast("已存档");
        g_game.state = STATE_GAME;
    } else {
        if (save_read(&g_game, act)) {
            g_game.log.count = 0;          /* 读档后重新记录历史 */
            g_game.ai_active = 0;
            /* “已知信息”不入档：留着旧局的记忆，下一次 AI 支线会把
               读档前后的对话混在一起当上下文。 */
            g_game.ai_memory[0] = '\0';
            g_ai_pending = 0;
            g_game.state = STATE_GAME;
            start_line(&g_game);
            toast("已读取");
        } else {
            SaveSlotInfo info;
            toast(save_status_text(save_slot_info(&g_game,act,&info)));
        }
    }
}

static void update_log(void)
{
    if (menu_update_log(&g_game)) g_game.state = STATE_GAME;
}

static void update_game(void)
{
    if (g_ai_pending) {
        if (IsKeyPressed(KEY_ESCAPE)) ai_cancel();
        return;
    }

    float dt = GetFrameTime();
    int fast = IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL);

    if (IsKeyPressed(KEY_ESCAPE)) {
        g_game.state = STATE_TITLE;
        return;
    }
    if (IsKeyPressed(KEY_S)) {
        /* AI 支线的台词在临时节点里，存档只记节点指针和行指针，
           存下来也还原不回去——直接不让存，免得读档后内容对不上。 */
        if (g_game.ai_active) {
            toast("AI 支线播放中，暂时不能存档");
            return;
        }
        g_prev_state = STATE_GAME;
        g_game.state = STATE_SAVE;
        return;
    }
    if (IsKeyPressed(KEY_L)) {
        g_prev_state = STATE_GAME;
        g_game.state = STATE_LOAD;
        return;
    }
    if (IsKeyPressed(KEY_TAB)) {
        menu_reset_log();
        g_game.state = STATE_LOG;
        return;
    }

    if (g_game.waiting_choice) {
        handle_choice(&g_game);
        return;
    }

    int advance_key = IsMouseButtonPressed(MOUSE_BUTTON_LEFT) ||
                      IsKeyPressed(KEY_SPACE) || IsKeyPressed(KEY_ENTER);

    if (advance_key) {
        if (!ui_is_done()) ui_finish();
        else               advance_game(&g_game);
    }

    if (fast && !g_game.finished && !g_game.waiting_choice && ui_is_done()) {
        g_skip_timer += dt;
        if (g_line_was_read && g_skip_timer > 0.05f) {
            g_skip_timer = 0.0f;
            advance_game(&g_game);
        }
    } else {
        g_skip_timer = 0.0f;
    }
}

/* ---------------- 绘制 ---------------- */

static void draw_ai_pending(void)
{
    const char *msg = "正在生成……  Esc 使用离线台词";
    float w = ui_text_width(msg, 24);
    DrawRectangle(0, 0, SCREEN_W, SCREEN_H, (Color){ 4, 6, 9, 150 });
    ui_draw_text(msg, (SCREEN_W - w) * 0.5f, SCREEN_H * 0.5f - 40, 24,
                 (Color){ 232, 196, 132, 255 });

    if (!ai_is_configured()) {
        const char *hint = "未检测到 API key，将使用离线兜底文本";
        float hw = ui_text_width(hint, 17);
        ui_draw_text(hint, (SCREEN_W - hw) * 0.5f, SCREEN_H * 0.5f + 6, 17,
                     (Color){ 110, 122, 138, 255 });
    }
}

static void draw_toast(float dt)
{
    if (g_toast_timer <= 0.0f) return;
    g_toast_timer -= dt;

    float tw = ui_text_width(g_toast, 20);
    float bx = SCREEN_W - tw - 60;
    DrawRectangle((int)bx - 18, SCREEN_H - 96, (int)tw + 36, 46,
                  (Color){ 20, 26, 34, 235 });
    ui_draw_text(g_toast, bx, SCREEN_H - 84, 20, (Color){ 226, 186, 118, 255 });
}

/* ---------------- 主 ---------------- */

int main(int argc, char **argv)
{
    const char *shot = NULL;
    const char *shot_node = NULL;
    int         shot_aff = 0;
    int         dump_prompt = 0;
    /* 逐个参数看：带值的开关要求后面确实还有一个参数。
       早先写成 i < argc - 1，结果 --prompt 放在最后时会被漏掉，
       “只想导出 JSON”变成了“直接开窗口”。 */
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--prompt") == 0) {
            dump_prompt = 1;
        } else if (strcmp(argv[i], "--shot") == 0 && i + 1 < argc) {
            shot = argv[++i];
        } else if (strcmp(argv[i], "--node") == 0 && i + 1 < argc) {
            shot_node = argv[++i];
        } else if (strcmp(argv[i], "--aff") == 0 && i + 1 < argc) {
            if (!parse_number(argv[++i],0,100,&shot_aff)) { fprintf(stderr,"--aff 需要 0 到 100 的整数\n"); return 1; }
        } else {
            fprintf(stderr, "看不懂的参数: %s\n", argv[i]);
            return 1;
        }
    }

#if defined(_WIN32)
    set_dpi_mode();
#endif

    if (!script_load(&g_game, "data/main.gal")) {
        fprintf(stderr, "剧本加载失败: data/main.gal\n");
        return 1;
    }
    printf("剧本已加载: %d 个节点\n", g_game.node_count);

    int cards = characters_load("data/characters.gal");
    if (cards<0) return 1;
    for (int i=0;cards && i<g_game.node_count;i++) {
        Node *node=g_game.nodes+i;
        for (int j=0;j<node->choice_count;j++) if (choice_is_ai(node->choices+j)) {
            char cid[MAX_ID],rid[MAX_ID];
            choice_split_ai(node->choices+j,cid,MAX_ID,rid,MAX_ID);
            if (!character_find(cid)) {
                fprintf(stderr,"节点 %s 选项 %d 找不到角色 %s\n",node->id,j+1,cid);
                return 1;
            }
        }
    }
    printf("角色卡已加载: %d 张\n", cards);

    /* 调试：把某条 AI 分支真正会发出去的 JSON 打到文件里，不用开窗口。
       用法: gal.exe --prompt --node meet --aff 55            */
    if (shot_node && script_find(&g_game,shot_node)<0) { fprintf(stderr,"找不到节点 %s\n",shot_node); return 1; }
    if (dump_prompt) {
        ai_preview_config();
        const char *nid = shot_node ? shot_node : "meet";
        if (shot_aff < 0)   shot_aff = 0;
        if (shot_aff > 100) shot_aff = 100;

        g_game.affinity = shot_aff;
        game_enter_node(&g_game, nid);

        const Node *sn = game_current_node(&g_game);
        int picked = -1;
        if (sn) {
            for (int i = 0; i < sn->choice_count; i++)
                if (choice_is_ai(&sn->choices[i])) { picked = i; break; }
        }
        if (!sn || picked < 0) {
            printf("节点 %s 没有 AI 分支\n", nid);
            return 1;
        }

        char cid[MAX_ID], rid[MAX_ID];
        choice_split_ai(&sn->choices[picked], cid, MAX_ID, rid, MAX_ID);

        AiPrompt p;
        fill_ai_prompt(&g_game, &sn->choices[picked], cid, &p);

        static char json[32768];
        if (ai_build_request_json(&p,json,sizeof json)<0) { fprintf(stderr,"请求序列化失败\n"); return 1; }
        FILE *out=fopen("prompt-preview.json","wb");
        if (!out) { perror("prompt-preview.json"); return 1; }
        int ok=fputs(json,out)!=EOF;
        if (fclose(out)!=0 || !ok) { fprintf(stderr,"无法写入请求预览\n"); return 1; }
        printf("prompt -> prompt-preview.json (%d 字节)\n", (int)strlen(json));
        ai_shutdown();
        return 0;
    }

    SetConfigFlags(FLAG_VSYNC_HINT);
    InitWindow(SCREEN_W, SCREEN_H, "秋日回声 — Galgame Demo");
    SetTargetFPS(60);

    /* raylib 默认把 ESC 绑成“关闭窗口”，WindowShouldClose() 在按 ESC 时
       会直接返回 true，导致游戏内按 ESC 想回标题却把程序关掉了。
       这里解除绑定，ESC 完全交给我们自己的状态机处理。 */
    SetExitKey(KEY_NULL);

    ui_init();
    if (shot) ai_preview_config(); else ai_init();
    if (!shot) menu_refresh_slots(&g_game);

    g_game.state = STATE_TITLE;

    /* 截图模式：绕开交互，直接渲染指定界面，用于检查排版 */
    if (shot) {
        if (strcmp(shot, "game") == 0) {
            game_restart(&g_game);
            g_game.state = STATE_GAME;
            start_line(&g_game);
        } else if (strcmp(shot, "choices") == 0) {
            game_restart(&g_game);
            game_enter_node(&g_game, "meet");
            g_game.line_index = g_game.nodes[g_game.node_index].line_count - 1;
            g_game.waiting_choice = 1;
            g_game.state = STATE_GAME;
            start_line(&g_game);
        } else if (strcmp(shot, "save") == 0) {
            game_restart(&g_game);
            menu_preview_slots(&g_game);
            g_game.state = STATE_SAVE;
        } else if (strcmp(shot, "ai") == 0) {
            /* 走一遍 AI 支线：无 key 时命中角色卡里的离线台词，按好感阶段取。
               --node 指定从哪个节点取第一条 AI 分支，--aff 指定好感度。 */
            game_restart(&g_game);
            g_game.affinity = shot_aff;
            const char *nid = shot_node ? shot_node : "meet";
            game_enter_node(&g_game, nid);
            g_game.state = STATE_GAME;

            const Node *sn = game_current_node(&g_game);
            int picked = -1;
            if (sn) {
                for (int i = 0; i < sn->choice_count; i++)
                    if (choice_is_ai(&sn->choices[i])) { picked = i; break; }
            }

            if (!sn || picked < 0) {
                printf("节点 %s 没有 AI 分支\n", nid);
            } else {
                char cid[MAX_ID], rid[MAX_ID];
                choice_split_ai(&sn->choices[picked], cid, MAX_ID, rid, MAX_ID);
                begin_ai_branch(&g_game, &sn->choices[picked], cid, rid);
                ai_poll();
                if (ai_state() == AI_DONE) finish_ai_branch(&g_game);
                printf("ai_state=%d  lines=%d  aff=%d  stage=%s\n",
                       ai_state(), g_game.ai_node.line_count, g_game.affinity,
                       character_stage_name(character_stage_of(g_game.affinity)));
            }
        } else if (strcmp(shot, "log") == 0) {
            game_restart(&g_game);
            game_enter_node(&g_game, "meet");
            for (int i = 0; i < g_game.nodes[g_game.node_index].line_count; i++) {
                const Line *ln = &g_game.nodes[g_game.node_index].lines[i];
                log_push(&g_game, ln->speaker, ln->text);
            }
            menu_reset_log();
            g_game.state = STATE_LOG;
        }

        ui_finish();
        for (int i = 0; i < 2; i++) {
            BeginDrawing();
            fix_hidpi_viewport();

            if (g_game.state == STATE_TITLE)      menu_draw_title();
            else if (g_game.state == STATE_SAVE)  menu_draw_slots(&g_game, 1);
            else if (g_game.state == STATE_LOAD)  menu_draw_slots(&g_game, 0);
            else if (g_game.state == STATE_LOG)   menu_draw_log(&g_game);
            else {
                ui_draw(&g_game);
                ui_draw_choices(&g_game, -1);
            }
            EndDrawing();
        }

        TakeScreenshot("shot.png");
        printf("screenshot -> shot.png  (state=%d)\n", g_game.state);
        ai_shutdown();
        ui_shutdown();
        CloseWindow();
        return 0;
    }

    int last_screen=-1;
    while (!WindowShouldClose() && !g_quit) {
        float dt = GetFrameTime();

        ai_poll();
        if (g_ai_pending && ai_state() == AI_DONE)   finish_ai_branch(&g_game);
        if (g_ai_pending && ai_state() == AI_FAILED) {
            g_ai_pending = 0;
            toast(ai_error());
            game_enter_index(&g_game, g_game.ai_return_index);
            start_line(&g_game);
        }

        switch (g_game.state) {
            case STATE_TITLE: update_title(); break;
            case STATE_GAME:  update_game();  break;
            case STATE_SAVE:
            case STATE_LOAD:  update_slots(); break;
            case STATE_LOG:   update_log();   break;
            default: break;
        }

        if (last_screen!=g_game.state) {
            last_screen=g_game.state;
            if (last_screen==STATE_TITLE || last_screen==STATE_SAVE || last_screen==STATE_LOAD)
                menu_refresh_slots(&g_game);
        }
        int fast = (g_game.state == STATE_GAME) &&
                   (IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL));
        ui_tick(dt, fast);

        BeginDrawing();
        fix_hidpi_viewport();

        switch (g_game.state) {
            case STATE_TITLE:
                menu_draw_title();
                break;
            case STATE_SAVE:
                ui_draw(&g_game);
                menu_draw_slots(&g_game, 1);
                break;
            case STATE_LOAD:
                menu_draw_slots(&g_game, 0);
                break;
            case STATE_LOG:
                ui_draw(&g_game);
                menu_draw_log(&g_game);
                break;
            default:
                ui_draw(&g_game);
                ui_draw_choices(&g_game, hovered_choice(&g_game));
                break;
        }

        if (g_ai_pending) draw_ai_pending();
        draw_toast(dt);

        EndDrawing();
    }

    ai_shutdown();
    ui_shutdown();
    CloseWindow();
    return 0;
}
