/* 存档 / 读档的离线单元测试。不依赖 raylib，可直接编译运行。
   编译: gcc tools/test_save.c src/script.c src/save.c src/util.c -Isrc -o test_save.exe
   运行: 在 gal 目录下执行 test_save.exe

   存档一律写进 test_save_tmp/（靠 GAL_SAVE_DIR 指定），跑完就删：
   早先直接写当前目录，跑一次测试就把玩家三号槽位的存档覆盖掉了；
   玩家自己有存档时，“空槽位读取失败”那条断言还会误报失败。 */

#include "game.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

#if defined(_WIN32)
#include <direct.h>
#define MAKE_DIR(p)   _mkdir(p)
#define REMOVE_DIR(p) _rmdir(p)
#define SET_ENV(s)    _putenv(s)
#else
#include <sys/stat.h>
#include <unistd.h>
#define MAKE_DIR(p)   mkdir(p, 0755)
#define REMOVE_DIR(p) rmdir(p)
#define SET_ENV(s)    putenv(s)
#endif

#define TMP_DIR "test_save_tmp"

static int failures = 0;

static void check(const char *name, int cond)
{
    printf("%s  %s\n", cond ? "[ok]  " : "[FAIL]", name);
    if (!cond) failures++;
}

static void tmp_path(int slot, char *out, int size)
{
    snprintf(out, (size_t)size, TMP_DIR "/save%d.sav", slot);
}

int main(void)
{
    static Game g;
    char path[160];

    /* 存档目录指到临时目录，测试与玩家存档彻底隔离 */
    static char env[64];
    snprintf(env, sizeof(env), "GAL_SAVE_DIR=%s", TMP_DIR);
    if (SET_ENV(env) != 0) {
        printf("无法设置 GAL_SAVE_DIR\n");
        return 1;
    }
    MAKE_DIR(TMP_DIR);            /* 已存在时返回 -1，无所谓 */

    if (!script_load(&g, "data/main.gal")) {
        printf("剧本加载失败\n");
        return 1;
    }
    printf("节点数 = %d，存档目录 = %s\n\n", g.node_count, TMP_DIR);

    /* ---- 正常往返 ---- */
    g.node_index  = 3;
    g.line_index  = 0;
    g.affinity    = 7;
    g.read_bits[3] = 0x5;

    check("保存返回成功", save_write(&g, 2) == 1);
    check("存档文件存在", save_exists(2) == 1);

    memset(&g, 0, sizeof(g));
    script_load(&g, "data/main.gal");

    check("读取返回成功", save_read(&g, 2) == 1);
    check("节点指针还原", g.node_index == 3);
    check("行指针还原", g.line_index == 0);
    check("好感度还原", g.affinity == 7);
    check("已读位图还原", g.read_bits[3] == 0x5);

    /* ---- 槽位信息（供存读档界面显示） ---- */
    SaveSlotInfo si;
    check("槽位信息读取成功", save_slot_info(2, &si) == 1);
    check("槽位信息标记为存在", si.exists == 1);
    check("槽位信息带时间戳", si.timestamp > 0);
    check("槽位预览非空", si.preview[0] != '\0');
    check("槽位预览有终止符", si.preview[sizeof(si.preview) - 1] == '\0');
    check("空槽位信息读取失败", save_slot_info(1, &si) == 0);

    /* ---- 越界行号应被夹回 0 ---- */
    g.node_index = 3;
    g.line_index = 9;          /* honest 节点只有 1 行 */
    save_write(&g, 2);
    save_read(&g, 2);
    check("越界行号夹回 0", g.line_index == 0);

    /* ---- 空槽位读取应失败 ---- */
    check("空槽位读取返回失败", save_read(&g, 1) == 0);

    /* ---- 越界槽位应被拒绝 ---- */
    check("非法槽位写拒绝", save_write(&g, 9) == 0);
    check("非法槽位读拒绝", save_read(&g, 9) == 0);

    /* ---- 损坏存档里的好感度不该漏到界面上 ---- */
    g.node_index = 3;
    g.line_index = 0;
    g.affinity   = 9999;
    save_write(&g, 2);
    check("好感度超上限夹回 100", save_read(&g, 2) == 1 && g.affinity == 100);
    check("槽位信息好感度也夹取", save_slot_info(2, &si) == 1 && si.affinity == 100);

    g.affinity = -50;
    save_write(&g, 2);
    check("好感度为负夹回 0", save_read(&g, 2) == 1 && g.affinity == 0);

    /* ---- 破坏 magic：拒绝读取，且不能污染当前这一局 ---- */
    g.node_index = 1;
    g.line_index = 0;
    g.affinity   = 7;
    g.read_bits[3] = 0x5;
    save_write(&g, 2);
    tmp_path(2, path, (int)sizeof(path));
    {
        FILE *f = fopen(path, "r+b");
        if (f) {
            unsigned int bad = 0xDEADBEEF;
            fwrite(&bad, sizeof(bad), 1, f);
            fclose(f);
        }
        check("magic 损坏后拒绝读取", save_read(&g, 2) == 0);
        check("读取失败不改动已读位图", g.read_bits[3] == 0x5);
        check("读取失败不改动进度",
              g.node_index == 1 && g.line_index == 0 && g.affinity == 7);
    }

    /* ---- 截断的存档（位图只写了一半）同样不能污染当前这一局 ---- */
    {
        g.node_index   = 3;
        g.line_index   = 0;
        g.affinity     = 7;
        g.read_bits[3] = 0x5;
        check("重写存档", save_write(&g, 2) == 1);

        static unsigned char buf[4096];
        size_t n = 0;
        FILE *in = fopen(path, "rb");
        if (in) { n = fread(buf, 1, sizeof(buf), in); fclose(in); }

        int keep = 20 + (int)(sizeof(int) * MAX_NODES / 2);   /* 头部 + 半张位图 */
        int ok   = (n >= (size_t)keep);
        FILE *out = fopen(path, "wb");
        if (out) { ok = ok && (fwrite(buf, 1, (size_t)keep, out) == (size_t)keep); fclose(out); }

        check("截断存档读取失败", ok && save_read(&g, 2) == 0);
        check("截断存档不污染已读位图", g.read_bits[3] == 0x5);
        check("截断存档不污染进度",
              g.node_index == 3 && g.line_index == 0 && g.affinity == 7);
    }

    /* ---- 收尾：临时目录里的存档全部删掉 ---- */
    for (int s = 0; s < SAVE_SLOTS; s++) {
        tmp_path(s, path, (int)sizeof(path));
        remove(path);
    }
    REMOVE_DIR(TMP_DIR);

    printf("\n%s\n", failures == 0 ? "全部通过" : "存在失败项");
    return failures == 0 ? 0 : 1;
}
