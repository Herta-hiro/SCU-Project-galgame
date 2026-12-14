#include "game.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* 存档实现说明：
 * 只序列化"可存档状态"——节点指针、行指针、好感度、已读位图，
 * 外加时间戳和一句台词预览，供存读档界面显示。
 * 瞬时状态（打字机进度、是否等待选择）不入档，读档后从该行开头显示。
 * 字段逐个写，不整体 fwrite 结构体，避免编译器对齐差异。 */

static void slot_path(int slot, char *buf, int size)
{
    /* 默认存在当前目录。单元测试用 GAL_SAVE_DIR 指到临时目录，
       免得跑一次测试就把玩家自己的存档覆盖掉。 */
    const char *dir = getenv("GAL_SAVE_DIR");
    if (dir && *dir) snprintf(buf, (size_t)size, "%s/save%d.sav", dir, slot);
    else            snprintf(buf, (size_t)size, "save%d.sav", slot);
}

int save_exists(int slot)
{
    if (slot < 0 || slot >= SAVE_SLOTS) return 0;
    char path[64];
    slot_path(slot, path, (int)sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f) return 0;
    fclose(f);
    return 1;
}

/* 取当前行前若干码点作为预览，避免槽位列表里出现半截汉字 */
static void make_preview(const Game *g, char *out, int size)
{
    out[0] = '\0';
    const Line *ln = game_current_line(g);
    if (!ln) return;

    if (ln->speaker[0]) {
        snprintf(out, (size_t)size, "%s：", ln->speaker);
        int used = (int)strlen(out);
        utf8_truncate(out + used, size - used, ln->text, 20);
    } else {
        utf8_truncate(out, size, ln->text, 24);
    }
}

int save_write(const Game *g, int slot)
{
    if (slot < 0 || slot >= SAVE_SLOTS) return 0;

    char path[64];
    slot_path(slot, path, (int)sizeof(path));

    FILE *f = fopen(path, "wb");
    if (!f) return 0;

    unsigned int magic = SAVE_MAGIC;
    unsigned int ver   = SAVE_VERSION;
    long long    ts    = (long long)time(NULL);
    char         preview[96];
    make_preview(g, preview, (int)sizeof(preview));

    fwrite(&magic, sizeof(magic), 1, f);
    fwrite(&ver,   sizeof(ver),   1, f);
    fwrite(&g->node_index, sizeof(int), 1, f);
    fwrite(&g->line_index, sizeof(int), 1, f);
    fwrite(&g->affinity,   sizeof(int), 1, f);
    fwrite(g->read_bits,   sizeof(int), MAX_NODES, f);
    fwrite(&ts, sizeof(ts), 1, f);
    fwrite(preview, 1, sizeof(preview), f);

    fclose(f);
    return 1;
}

int save_read(Game *g, int slot)
{
    if (slot < 0 || slot >= SAVE_SLOTS) return 0;

    char path[64];
    slot_path(slot, path, (int)sizeof(path));

    FILE *f = fopen(path, "rb");
    if (!f) return 0;

    unsigned int magic = 0, ver = 0;
    if (fread(&magic, sizeof(magic), 1, f) != 1 ||
        fread(&ver,   sizeof(ver),   1, f) != 1 ||
        magic != SAVE_MAGIC || ver < 1 || ver > SAVE_VERSION) {
        fclose(f);
        return 0;
    }

    int node_index = 0, line_index = 0, affinity = 0;
    int bits[MAX_NODES];
    if (fread(&node_index, sizeof(int), 1, f) != 1 ||
        fread(&line_index, sizeof(int), 1, f) != 1 ||
        fread(&affinity,   sizeof(int), 1, f) != 1 ||
        fread(bits, sizeof(int), MAX_NODES, f) != MAX_NODES) {
        fclose(f);
        return 0;
    }

    /* v2 起才有时间戳和预览，旧档跳过即可 */
    if (ver >= 2) {
        long long ts = 0;
        char preview[96];
        if (fread(&ts, sizeof(ts), 1, f) != 1) { fclose(f); return 0; }
        if (fread(preview, 1, sizeof(preview), f) != sizeof(preview)) {
            fclose(f);
            return 0;
        }
    }
    fclose(f);

    /* 校验节点指针有效，防止旧档指向已删除的节点 */
    if (node_index < 0 || node_index >= g->node_count) return 0;
    if (line_index < 0 || line_index >= g->nodes[node_index].line_count) line_index = 0;
    if (affinity < 0)   affinity = 0;      /* 损坏的存档不该让界面显示“好感度 99999” */
    if (affinity > 100) affinity = 100;

    /* 全部校验通过才动 g。早先直接 fread 进 g->read_bits，
       读到一半失败时位图已经被文件内容覆盖：界面提示“该槽位没有存档”，
       可这一局的已读状态已经被污染，Ctrl 快进会跳过没读过的行。 */
    game_enter_index(g, node_index);
    g->line_index = line_index;
    g->affinity   = affinity;
    memcpy(g->read_bits, bits, sizeof(bits));
    return 1;
}

int save_slot_info(int slot, SaveSlotInfo *info)
{
    memset(info, 0, sizeof(*info));
    if (slot < 0 || slot >= SAVE_SLOTS) return 0;

    char path[64];
    slot_path(slot, path, (int)sizeof(path));

    FILE *f = fopen(path, "rb");
    if (!f) return 0;

    unsigned int magic = 0, ver = 0;
    if (fread(&magic, sizeof(magic), 1, f) != 1 ||
        fread(&ver,   sizeof(ver),   1, f) != 1 ||
        magic != SAVE_MAGIC || ver < 1 || ver > SAVE_VERSION) {
        fclose(f);
        return 0;
    }

    if (fread(&info->node_index, sizeof(int), 1, f) != 1 ||
        fread(&info->line_index, sizeof(int), 1, f) != 1 ||
        fread(&info->affinity,   sizeof(int), 1, f) != 1) {
        fclose(f);
        return 0;
    }

    /* 跳过已读位图，再取时间戳和预览 */
    fseek(f, (long)(sizeof(int) * MAX_NODES), SEEK_CUR);

    if (ver >= 2) {
        if (fread(&info->timestamp, sizeof(long long), 1, f) != 1) {
            info->timestamp = 0;
        }
        if (fread(info->preview, 1, sizeof(info->preview), f) != sizeof(info->preview)) {
            info->preview[0] = '\0';
        }
        /* 读满 96 字节不一定带终止符：手工改过或损坏的存档会让界面
           一路读到栈上相邻的内容去。 */
        info->preview[sizeof(info->preview) - 1] = '\0';
    }

    fclose(f);

    if (info->affinity < 0)   info->affinity = 0;
    if (info->affinity > 100) info->affinity = 100;

    info->exists = 1;
    return 1;
}
