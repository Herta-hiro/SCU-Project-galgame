/* gcc -std=c11 -Isrc tools/test_save.c src/script.c src/save.c src/util.c -o test_save.exe */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "game.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#include <process.h>
#define make_dir(p) _mkdir(p)
#define set_dir(p) _putenv_s("GAL_SAVE_DIR",p)
#define pid() _getpid()
#else
#include <unistd.h>
#include <sys/stat.h>
#define make_dir(p) mkdir(p,0700)
#define set_dir(p) setenv("GAL_SAVE_DIR",p,1)
#define pid() getpid()
#endif

static int checks;
#define CHECK(expr) do { checks++; if (!(expr)) { fprintf(stderr,"line %d: %s\n",__LINE__,#expr); exit(1); } } while (0)
static Game g,before;
static char path[180];
static SaveSlotInfo si;

static void fixture(const unsigned char *bytes,size_t n)
{
    FILE *f=fopen(path,"wb");
    CHECK(f && fwrite(bytes,1,n,f)==n && fclose(f)==0);
}

static void reject(SlotStatus expected)
{
    memset(g.read_bits,0x2a,sizeof g.read_bits);
    g.affinity=42;
    memcpy(&before,&g,sizeof g);
    CHECK(save_slot_info(&g,2,&si)==expected && !si.exists);
    CHECK(!save_read(&g,2));
    CHECK(memcmp(&before,&g,sizeof g)==0);
}

int main(void)
{
    char dir[128];
    snprintf(dir,sizeof dir,"test_save_tmp_%lld_%ld_abcdefghijklmnopqrstuvwxyz0123456789",(long long)time(NULL),(long)pid());
    CHECK(strlen(dir)>58 && make_dir(dir)==0 && set_dir(dir)==0);
    snprintf(path,sizeof path,"%s/save2.sav",dir);
    CHECK(script_load(&g,"data/main.gal"));
    reject(SLOT_EMPTY);
    game_restart(&g);
    game_enter_node(&g,"meet");
    int meet=g.node_index;
    CHECK(meet>0 && g.nodes[meet].line_count>=3);
    g.read_bits[meet]=5;
    CHECK(!save_write(&g,9) && !save_read(&g,-1));
    g.line_index=99;
    CHECK(!save_write(&g,0));
    g.line_index=1;
    for (int i=0;i<3;i++) { g.affinity=10+i; CHECK(save_write(&g,i)); }
    for (int i=0;i<3;i++) {
        game_restart(&g);
        CHECK(save_read(&g,i) && g.affinity==10+i && g.node_index==meet && g.line_index==1);
        CHECK(g.read_bits[meet]==5);
        CHECK(save_slot_info(&g,i,&si)==SLOT_OK && si.exists && si.timestamp>0);
        CHECK(si.preview[0] && !si.preview[sizeof si.preview-1] && si.affinity==g.affinity);
    }
    Node temp=g.nodes[1]; g.nodes[1]=g.nodes[meet]; g.nodes[meet]=temp;
    CHECK(save_read(&g,2) && g.node_index==1 && g.read_bits[1]==5);
    Line line=g.nodes[1].lines[0];
    g.nodes[1].lines[0]=g.nodes[1].lines[1]; g.nodes[1].lines[1]=line;
    CHECK(save_read(&g,2) && g.line_index==0 && !g.read_bits[1]);
    strcpy(g.nodes[1].lines[0].text,"changed");
    reject(SLOT_MISMATCH);
    CHECK(script_load(&g,"data/main.gal"));
    g.affinity=9999;
    CHECK(save_write(&g,2) && save_read(&g,2) && g.affinity==100);
    CHECK(save_slot_info(&g,2,&si)==SLOT_OK && si.affinity==100);
    g.affinity=-50;
    CHECK(save_write(&g,2) && save_read(&g,2) && !g.affinity);
    memset(g.read_bits,0x55,sizeof g.read_bits);
    CHECK(save_write(&g,2));
    unsigned char bytes[8192];
    FILE *f=fopen(path,"rb");
    CHECK(f);
    size_t n=fread(bytes,1,sizeof bytes,f);
    CHECK(n>200 && n<sizeof bytes && !ferror(f) && fclose(f)==0);
    fixture(bytes,n/2); reject(SLOT_CORRUPT);
    bytes[n-10]^=1; fixture(bytes,n); reject(SLOT_CORRUPT);
    bytes[4]=99; fixture(bytes,n); reject(SLOT_UNSUPPORTED);
    bytes[0]=0; fixture(bytes,n); reject(SLOT_CORRUPT);
    unsigned char old[380]={'1','L','A','G',1};
    old[16]=19; old[20]=3;
    fixture(old,276); CHECK(save_read(&g,2) && g.affinity==19 && g.read_bits[0]==3);
    fixture(old,20); reject(SLOT_CORRUPT);
    old[4]=2;
    utf8_truncate((char *)old+284,96,g.nodes[0].lines[0].text,24);
    fixture(old,380); CHECK(save_read(&g,2) && g.node_index==0);
    fixture(old,20); reject(SLOT_CORRUPT);
    old[284]='X'; fixture(old,380); reject(SLOT_MISMATCH);
    printf("save: %d checks passed (%s)\n",checks,dir);
    return 0;
}
