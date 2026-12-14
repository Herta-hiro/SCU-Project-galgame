#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "game.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#ifdef _WIN32
#include <windows.h>
#include <io.h>
typedef wchar_t PathChar;
#define open_read(p) _wfopen(p,L"rb")
#define open_new(p) _wfopen(p,L"wbx")
#define discard(p) _wremove(p)
#define sync_file(f) _commit(_fileno(f))
#define replace_file(a,b) MoveFileExW(a,b,MOVEFILE_REPLACE_EXISTING|MOVEFILE_WRITE_THROUGH)
#else
#include <unistd.h>
typedef char PathChar;
#define open_read(p) fopen(p,"rb")
#define open_new(p) fopen(p,"wbx")
#define discard(p) remove(p)
#define sync_file(f) fsync(fileno(f))
#define replace_file(a,b) (rename(a,b)==0)
#endif

static PathChar *slot_path(int slot, int temporary)
{
    if (slot<0 || slot>=SAVE_SLOTS) return NULL;
#ifdef _WIN32
    const wchar_t *dir=_wgetenv(L"GAL_SAVE_DIR");
    if (!dir || !*dir) dir=L".";
    size_t cap=wcslen(dir)+64;
    wchar_t *p=calloc(cap,sizeof(*p));
    if (!p) return NULL;
    int n=swprintf(p,cap,L"%ls/save%d.sav",dir,slot);
    if (temporary && n>0 && (size_t)n<cap) {
        int k=swprintf(p+n,cap-n,L".%lu.tmp",(unsigned long)GetCurrentProcessId());
        n=k>0?n+k:-1;
    }
#else
    const char *dir=getenv("GAL_SAVE_DIR");
    if (!dir || !*dir) dir=".";
    size_t cap=strlen(dir)+64;
    char *p=malloc(cap);
    if (!p) return NULL;
    int n=temporary ? snprintf(p,cap,"%s/save%d.sav.%ld.tmp",dir,slot,(long)getpid())
                    : snprintf(p,cap,"%s/save%d.sav",dir,slot);
#endif
    if (n<0 || (size_t)n>=cap) { free(p); return NULL; }
    return p;
}

/* v1/v2 固定为 64 个小端 32 位掩码。v3 以节点 id 和台词指纹定位。 */
enum { LEGACY_NODES=64, V1_SIZE=276, V2_SIZE=380, ID_BYTES=32, PREVIEW=96,
       HEADER=8+4+8+PREVIEW+ID_BYTES+4+8+4, RECORD=ID_BYTES+8+4,
       CAPACITY=HEADER+RECORD*MAX_NODES+8+V2_SIZE };
_Static_assert(MAX_ID<=ID_BYTES && MAX_LINES<=31,"update save format");

static void put(unsigned char *p, uint64_t value, int bytes)
{
    for (int i=0;i<bytes;i++,value>>=8) p[i]=(unsigned char)value;
}

static uint64_t get(const unsigned char *p,int bytes)
{
    uint64_t x=0;
    while (bytes) x=(x<<8)|p[--bytes];
    return x;
}

static uint64_t hash(uint64_t h,const void *data,size_t size)
{
    const unsigned char *p=data;
    while (size--) h=(h ^ *p++)*UINT64_C(1099511628211);
    return h;
}
#define SEED UINT64_C(14695981039346656037)
static uint64_t line_hash(uint64_t h,const Line *ln)
{
    h=hash(h,ln->speaker,strlen(ln->speaker)+1);
    return hash(h,ln->text,strlen(ln->text)+1);
}
static uint64_t node_hash(const Node *node)
{
    uint64_t h=SEED;
    for (int i=0;i<node->line_count;i++) h=line_hash(h,node->lines+i);
    return h;
}

static void preview(const Line *ln,char *dst)
{
    int n=0;
    if (ln->speaker[0]) n=snprintf(dst,PREVIEW,"%s：",ln->speaker);
    utf8_truncate(dst+n,PREVIEW-n,ln->text,n?20:24);
}

int save_write(const Game *g,int slot)
{
    const Line *ln=game_current_line(g);
    if (!ln || g->ai_active || g->node_count>MAX_NODES) return 0;
    unsigned char buf[CAPACITY]={0};
    put(buf,SAVE_MAGIC,4); put(buf+4,SAVE_VERSION,4);
    put(buf+8,(uint32_t)g->affinity,4); put(buf+12,time(NULL),8);
    preview(ln,(char *)buf+20);
    strcpy((char *)buf+116,g->nodes[g->node_index].id);
    put(buf+148,g->line_index,4); put(buf+152,line_hash(SEED,ln),8);
    put(buf+160,g->node_count,4);
    size_t len=HEADER;
    for (int i=0;i<g->node_count;i++,len+=RECORD) {
        strcpy((char *)buf+len,g->nodes[i].id);
        put(buf+len+32,node_hash(g->nodes+i),8);
        put(buf+len+40,g->read_bits[i],4);
    }
    put(buf+len,hash(SEED,buf,len),8); len+=8;
    PathChar *path=slot_path(slot,0), *tmp=slot_path(slot,1);
    FILE *f=path && tmp ? open_new(tmp) : NULL;
    int ok=0;
    if (f) {
        ok=fwrite(buf,1,len,f)==len && fflush(f)==0 && sync_file(f)==0;
        if (fclose(f)!=0) ok=0;
        if (ok) ok=replace_file(tmp,path);
        if (!ok) discard(tmp);
    }
    free(tmp); free(path);
    return ok;
}

/* 已发布第一章的旧下标，仅用于迁移。旧版无法识别的剧本不猜测位置。 */
static const char *const old_ids[]={"start","wander","meet","after_meet_cold","after_meet",
    "day2","day2_cold","after_day2","after_index","rain_cold","after_rain","exam_week","after_exam","ending"};

static SlotStatus decode(const Game *g,int slot,SaveSlotInfo *info,int *bits)
{
    PathChar *path=slot_path(slot,0);
    if (!path) return SLOT_IO;
    FILE *f=open_read(path);
    int err=errno;
    free(path);
    if (!f) return err==ENOENT ? SLOT_EMPTY : SLOT_IO;
    unsigned char b[CAPACITY];
    size_t n=fread(b,1,sizeof b,f);
    int bad=ferror(f);
    fclose(f);
    if (bad) return SLOT_IO;
    if (n<8) return SLOT_CORRUPT;
    uint32_t magic=(uint32_t)get(b,4);
    if (magic!=SAVE_MAGIC && magic!=LEGACY_MAGIC) return SLOT_CORRUPT;
    uint32_t ver=(uint32_t)get(b+4,4);
    if (!ver || ver>SAVE_VERSION || (ver<3)!=(magic==LEGACY_MAGIC)) return SLOT_UNSUPPORTED;
    int idx, row;
    if (ver<3) {
        if (n!=(ver==1?V1_SIZE:V2_SIZE)) return SLOT_CORRUPT;
        uint32_t old=(uint32_t)get(b+8,4);
        if (old>=sizeof old_ids/sizeof *old_ids) return SLOT_MISMATCH;
        idx=script_find(g,old_ids[old]); row=(int32_t)get(b+12,4);
        if (idx<0 || row<0 || row>=g->nodes[idx].line_count) return SLOT_MISMATCH;
        info->affinity=(int32_t)get(b+16,4);
        preview(&g->nodes[idx].lines[row],info->preview);
        if (ver==2) {
            info->timestamp=(long long)get(b+276,8);
            if (strncmp(info->preview,(char *)b+284,PREVIEW)) return SLOT_MISMATCH;
        }
        for (size_t i=0;i<sizeof old_ids/sizeof *old_ids;i++) {
            int j=script_find(g,old_ids[i]);
            if (j>=0) bits[j]=(int)(get(b+20+i*4,4)&((1u<<g->nodes[j].line_count)-1));
        }
    } else {
        if (n<HEADER+8 || n==sizeof b || get(b+n-8,8)!=hash(SEED,b,n-8)) return SLOT_CORRUPT;
        uint64_t count=get(b+160,4);
        if (count>MAX_NODES || n!=HEADER+count*RECORD+8 || !memchr(b+116,0,ID_BYTES)) return SLOT_CORRUPT;
        idx=script_find(g,(char *)b+116);
        if (idx<0) return SLOT_MISMATCH;
        const Node *node=g->nodes+idx;
        row=(int32_t)get(b+148,4);
        uint64_t wanted=get(b+152,8);
        if (row<0 || row>=node->line_count || line_hash(SEED,node->lines+row)!=wanted) {
            row=-1;
            for (int i=0;i<node->line_count;i++) if (line_hash(SEED,node->lines+i)==wanted) {
                if (row>=0) return SLOT_MISMATCH;
                row=i;
            }
            if (row<0) return SLOT_MISMATCH;
        }
        info->affinity=(int32_t)get(b+8,4);
        info->timestamp=(long long)get(b+12,8);
        preview(node->lines+row,info->preview);
        for (size_t p=HEADER;p<n-8;p+=RECORD) {
            if (!memchr(b+p,0,ID_BYTES)) return SLOT_CORRUPT;
            int j=script_find(g,(char *)b+p);
            if (j>=0 && node_hash(g->nodes+j)==get(b+p+32,8))
                bits[j]=(int)(get(b+p+40,4)&((1u<<g->nodes[j].line_count)-1));
        }
    }
    if (info->affinity<0) info->affinity=0;
    if (info->affinity>100) info->affinity=100;
    info->node_index=idx; info->line_index=row; info->exists=1;
    return SLOT_OK;
}

SlotStatus save_slot_info(const Game *g,int slot,SaveSlotInfo *info)
{
    int bits[MAX_NODES]={0};
    memset(info,0,sizeof *info);
    info->status=decode(g,slot,info,bits);
    return info->status;
}

const char *save_status_text(SlotStatus status)
{
    switch (status) {
        case SLOT_EMPTY: return "空槽位";
        case SLOT_CORRUPT: return "存档损坏";
        case SLOT_UNSUPPORTED: return "存档版本不支持";
        case SLOT_MISMATCH: return "存档与当前剧本不匹配";
        case SLOT_IO: return "无法访问存档";
        default: return "可读取";
    }
}

int save_read(Game *g,int slot)
{
    SaveSlotInfo info={0};
    int bits[MAX_NODES]={0};
    if (decode(g,slot,&info,bits)!=SLOT_OK) return 0;
    game_enter_index(g,info.node_index);
    g->line_index=info.line_index;
    g->affinity=info.affinity;
    memcpy(g->read_bits,bits,sizeof bits);
    g->ai_active=0; g->ai_return_index=-1; g->ai_memory[0]=0; g->log.count=0;
    return 1;
}
