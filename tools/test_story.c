/* 离线第一章基线。测试程序不加载用户配置，也不调用网络。 */
#include "ai.h"
#include "character.h"
#include <assert.h>
#include <string.h>

static Game g;
static int paths,lo=101,hi,ai_max,stages;
static void walk(int index,int score,int depth)
{
    assert(index>=0 && depth<=g.node_count);
    Node *n=g.nodes+index;
    if (!n->choice_count) {
        assert(!strcmp(n->id,"ending"));
        paths++;
        if (score<lo) lo=score;
        if (score>hi) hi=score;
    }
    for (int i=0;i<n->choice_count;i++) {
        Choice *c=n->choices+i;
        int next=score+c->affinity;
        if (next<0) next=0;
        if (next>100) next=100;
        char cid[MAX_ID],rid[MAX_ID];
        const char *target=c->target;
        if (choice_is_ai(c)) {
            choice_split_ai(c,cid,sizeof cid,rid,sizeof rid);
            const CharacterCard *card=character_find(cid);
            assert(card);
            int stage=character_stage_of(next);
            stages|=1<<stage;
            if (next>ai_max) ai_max=next;
            const char *text=character_offline(card,n->id,i+1,stage);
            assert(text!=card->offline[stage] && ai_parse_reply(text,card->name,0,NULL));
            target=rid;
        }
        walk(script_find(&g,target),next,depth+1);
    }
}

static void replay(const char *input,int result,const char *expected)
{
    FILE *f=tmpfile();
    assert(f && fputs(input,f)>=0);
    rewind(f);
    char reply[AI_REPLY_MAX];
    assert(ai_read_stream(f,reply)==result);
    if (expected) assert(!strcmp(reply,expected));
    fclose(f);
}

int main(void)
{
    assert(script_load(&g,"data/main.gal") && characters_load("data/characters.gal")==1);
    walk(0,0,0);
    printf("paths=%d scores=%d..%d ai_max=%d stage_mask=%d\n",paths,lo,hi,ai_max,stages);
    assert(paths==1536 && lo==5 && hi==34 && ai_max==29 && stages==3);
    int x;
    assert(!parse_number("2147483647",-100,100,&x) && !parse_number("３",-100,100,&x));
    assert(!parse_number("3x",-100,100,&x) && parse_number("-3",-100,100,&x) && x==-3);
    replay("data: {\"choices\":[{\"delta\":{\"content\":\"A\"},\"finish_reason\":\"stop\"}]}\n",1,"A");
    replay("data: {\"choices\":[{\"delta\":{\"content\":\"A\"}}]}\ndata: {\"choices\":[{\"delta\":{\"content\" : \"B\"}}]}\ndata: [DONE]\n",1,"AB");
    replay("data: {\"choices\":[{\"delta\":{\"content\":\"A\"},\"finish_reason\":\"length\"}]}\ndata: [DONE]\n",AI_SSE_TRUNCATED,NULL);
    replay("data: {\"choices\":[{\"delta\":{\"content\":\"A\"}}]}\n",0,NULL);
    replay("data: {\"choices\":[{\"delta\":{\"content\":\"\\uD83D\\uDE00\"}}]}\ndata: [DONE]\n",1,"\xf0\x9f\x98\x80");
    char event[1024]="data: {\"choices\":[{\"delta\":{\"content\":\"ABCD",delta[512];
    for (int i=0;i<169;i++) strcat(event,"中");
    strcat(event,"\"}}]}");
    assert(ai_parse_sse_line(event,delta,512)==511 && !strcmp(delta+508,"中"));
    assert(ai_parse_sse_line(event,delta,511)==AI_SSE_TRUNCATED && strlen(delta)==508);
    assert(!ai_parse_reply("玩家：不行","沈知霁",0,NULL));
    assert(!ai_parse_reply("旁白：  ","沈知霁",0,NULL));
    assert(ai_parse_reply("沈知霁:注意：下雨\n旁白：雨声。\n沈知霁：嗯。","沈知霁",1,&g.ai_node)==3);
    assert(!strcmp(g.ai_node.lines[0].text,"注意：下雨"));
    puts("story, SSE and UTF-8 passed");
}
