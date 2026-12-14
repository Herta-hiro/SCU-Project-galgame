#include "ai.h"
#include <string.h>
#include <stdlib.h>

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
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

/* JSON 游标只提取第一条 choice 的正文和结束原因，其他值按层级跳过。 */
typedef struct { const char *p; char *out; int cap,used,reason,overflow; } Event;
enum Scope { ROOT, CHOICES, CHOICE, DELTA, SKIP, CONTENT, FINISH };
static void space(Event *e) { e->p+=strspn(e->p," \r\n\t"); }
static int hex4(Event *e)
{
    int value=0;
    for (int i=0;i<4;i++) {
        int d=hex_val(*e->p);
        if (d<0) return -1;
        value=16*value+d; e->p++;
    }
    return value;
}

static int string(Event *e,char *dst,int cap)
{
    if (*e->p!='"') return -1;
    e->p++;
    int used=0,full=0;
    while (*e->p!='"') {
        char bytes[4];
        int n=1;
        if ((unsigned char)*e->p<32) return -1;
        if (*e->p=='\\') {
            e->p++;
            if (*e->p=='u') {
                e->p++;
                int cp=hex4(e);
                if (cp<=0) return -1;
                if (cp>=0xd800 && cp<=0xdbff) {
                    if (strncmp(e->p,"\\u",2)) return -1;
                    e->p+=2;
                    int low=hex4(e);
                    if (low<0xdc00 || low>0xdfff) return -1;
                    cp=0x10000+(cp-0xd800)*1024+low-0xdc00;
                } else if (cp>=0xdc00 && cp<=0xdfff) return -1;
                n=encode_utf8(cp,bytes);
            } else {
                const char *esc="ntbrf\"\\/";
                const char *at=strchr(esc,*e->p);
                if (!*e->p || !at) return -1;
                bytes[0]="\n\t\b\r\f\"\\/"[at-esc]; e->p++;
            }
        } else {
            n=utf8_seq_len(e->p);
            if (n==1 && (unsigned char)*e->p>=128) return -1;
            memcpy(bytes,e->p,n); e->p+=n;
        }
        if (!dst) continue;
        if (used+n>=cap) full=1;
        if (!full) { memcpy(dst+used,bytes,n); used+=n; }
    }
    e->p++;
    if (dst) dst[used]=0;
    return full ? -2 : used;
}

static int value(Event *e,enum Scope scope,int depth)
{
    if (depth>24) return 0;
    space(e);
    char c=*e->p;
    if (scope==CONTENT || scope==FINISH) {
        if (!strncmp(e->p,"null",4)) { e->p+=4; return 1; }
        if (scope==CONTENT) {
            int n=string(e,e->out,e->cap);
            if (n==-2) e->overflow=1;
            else if (n<0) return 0;
            else e->used=n;
        } else {
            char why[64];
            if (string(e,why,sizeof why)<0) return 0;
            e->reason=!strcmp(why,"stop") ? 1 : !strcmp(why,"length") ? -2 : -3;
        }
        return 1;
    }
    if (c=='{' || c=='[') {
        char end=c=='{' ? '}' : ']';
        e->p++; space(e);
        if (*e->p==end) { e->p++; return 1; }
        for (int i=0;;i++) {
            enum Scope sub=SKIP;
            if (c=='{') {
                char key[80];
                space(e);
                if (string(e,key,sizeof key)<0) return 0;
                space(e);
                if (*e->p!=':') return 0;
                e->p++;
                if (scope==ROOT && !strcmp(key,"error")) return 0;
                if (scope==ROOT && !strcmp(key,"choices")) sub=CHOICES;
                if (scope==CHOICE && !strcmp(key,"delta")) sub=DELTA;
                if (scope==CHOICE && !strcmp(key,"finish_reason")) sub=FINISH;
                if (scope==DELTA && !strcmp(key,"content")) sub=CONTENT;
            } else if (scope==CHOICES && !i) sub=CHOICE;
            if (!value(e,sub,depth+1)) return 0;
            space(e);
            if (*e->p==end) { e->p++; return 1; }
            if (*e->p!=',') return 0;
            e->p++;
        }
    }
    if (scope!=SKIP) return 0;
    if (c=='"') return string(e,NULL,0)>=0;
    if (!strncmp(e->p,"true",4) || !strncmp(e->p,"null",4)) { e->p+=4; return 1; }
    if (!strncmp(e->p,"false",5)) { e->p+=5; return 1; }
    if (c!='-' && (c<'0' || c>'9')) return 0;
    char *end;
    strtod(e->p,&end);
    if (end==e->p) return 0;
    e->p=end;
    return 1;
}

static int event(const char *line,char *delta,int size,int *reason)
{
    if (!delta || size<1 || !line) return AI_SSE_INVALID;
    delta[0]=0;
    line+=strspn(line," \t");
    if (strncmp(line,"data:",5)) return 0;
    Event e={.p=line+5,.out=delta,.cap=size};
    space(&e);
    if (!strncmp(e.p,"[DONE]",6) && !e.p[6+strspn(e.p+6," \t\r\n")]) return AI_SSE_DONE;
    if (!value(&e,ROOT,0)) return AI_SSE_INVALID;
    space(&e);
    if (*e.p) return AI_SSE_INVALID;
    if (e.reason) *reason=e.reason;
    if (e.reason<0) return e.reason;
    return e.overflow ? AI_SSE_TRUNCATED : e.used;
}

int ai_parse_sse_line(const char *line,char *delta,int size)
{
    int reason=0;
    return event(line,delta,size,&reason);
}

int ai_read_stream(FILE *f,char reply[AI_REPLY_MAX])
{
    char line[32768],delta[AI_REPLY_MAX];
    int used=0,done=0,reason=0;
    reply[0]=0;
    while (fgets(line,sizeof line,f)) {
        if (!strchr(line,'\n') && !feof(f)) return AI_SSE_TRUNCATED;
        int n=event(line,delta,sizeof delta,&reason);
        if (n==AI_SSE_DONE) { done=1; break; }
        if (n<0) return n;
        if (used+n>=AI_REPLY_MAX) return AI_SSE_TRUNCATED;
        memcpy(reply+used,delta,n+1); used+=n;
    }
    return !ferror(f) && used && (done || reason==1);
}

static char *trim(char *s)
{
    s+=strspn(s," \r\t");
    size_t n=strlen(s);
    while (n && strchr(" \t\r",s[n-1])) s[--n]=0;
    return s;
}

int ai_parse_reply(const char *reply,const char *name,int generated,Node *out)
{
    int count=0;
    if (out) out->line_count=0;
    while (*reply) {
        size_t n=strcspn(reply,"\n");
        char buf[MAX_TEXT+44];
        if (n>=sizeof buf) return 0;
        memcpy(buf,reply,n); buf[n]=0;
        reply+=n+!!reply[n];
        char *speaker=trim(buf);
        if (!*speaker) continue;
        char *a=strchr(speaker,':'), *b=strstr(speaker,"：");
        char *sep=(!a || (b && b<a))?b:a;
        if (!sep || count>=MAX_LINES) return 0;
        *sep=0;
        char *text=trim(sep+(sep==b?3:1));
        speaker=trim(speaker);
        if (!*text || strlen(text)>=MAX_TEXT || !*speaker || strlen(speaker)>=sizeof(((Line *)0)->speaker) ||
            (strcmp(speaker,name) && strcmp(speaker,"旁白")) || strstr(text,"```") || strstr(text,"**")) return 0;
        for (const char *p=text;*p;p+=utf8_seq_len(p))
            if ((unsigned char)*p<32 || ((unsigned char)*p>=128 && utf8_seq_len(p)==1)) return 0;
        if (out) {
            Line *ln=out->lines+count;
            utf8_copy(ln->speaker,sizeof ln->speaker,speaker);
            utf8_copy(ln->text,sizeof ln->text,text);
        }
        count++;
    }
    if (generated && (count<3 || count>5)) return 0;
    if (out) out->line_count=count;
    return count;
}
