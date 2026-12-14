#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "ai.h"
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#define process_id() ((unsigned long)GetCurrentProcessId())
#else
#include <spawn.h>
#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
#include <errno.h>
#include <time.h>
extern char **environ;
#define process_id() ((unsigned long)getpid())
#endif

#define URL "https://api.deepseek.com/chat/completions"
/* curl 自己接收 SSE。工作线程等待子进程，可在关窗或取消时中止等待。 */
static int transfer(char *hdr,char *body,char *out)
{
#ifdef _WIN32
    char cmd[512];
    snprintf(cmd,sizeof cmd,"curl.exe -q -fsN --connect-timeout 8 --max-time 90 -H @%s -d @%s -o %s " URL,hdr,body,out);
    STARTUPINFOA si={.cb=sizeof si};
    PROCESS_INFORMATION pi={0};
    if (!CreateProcessA(NULL,cmd,NULL,NULL,FALSE,CREATE_NO_WINDOW,NULL,NULL,&si,&pi)) return 0;
    CloseHandle(pi.hThread);
    DWORD state;
    while ((state=WaitForSingleObject(pi.hProcess,30))==WAIT_TIMEOUT && !ai_cancelled()) {}
    if (state!=WAIT_OBJECT_0) {
        TerminateProcess(pi.hProcess,1);
        WaitForSingleObject(pi.hProcess,1000);
    }
    DWORD code=1;
    int ok=GetExitCodeProcess(pi.hProcess,&code) && code==0;
    CloseHandle(pi.hProcess);
    return ok;
#else
    char header[96], request[96];
    snprintf(header,sizeof header,"@%s",hdr);
    snprintf(request,sizeof request,"@%s",body);
    char *argv[]={"curl","-q","-fsN","--connect-timeout","8","--max-time","90",
                  "-H",header,"-d",request,"-o",out,URL,NULL};
    pid_t pid;
    if (posix_spawnp(&pid,"curl",NULL,NULL,argv,environ)) return 0;
    int status;
    for (;;) {
        pid_t rc=waitpid(pid,&status,WNOHANG);
        if (rc==pid) return WIFEXITED(status) && WEXITSTATUS(status)==0;
        if (rc<0 && errno!=EINTR) return 0;
        if (ai_cancelled()) {
            kill(pid,SIGKILL);
            while (waitpid(pid,&status,0)<0 && errno==EINTR) {}
            return 0;
        }
        nanosleep(&(struct timespec){0,30000000},NULL);
    }
#endif
}

static int write_text(const char *path,const char *s)
{
    FILE *f=fopen(path,"wb");
    if (!f) return 0;
    int ok=fputs(s,f)!=EOF;
    return fclose(f)==0 && ok;
}

int ai_transfer(const char *body,const char *key,char reply[AI_REPLY_MAX])
{
    char req[80],hdr[80],out[80],headers[320];
    snprintf(req,sizeof req,"data/cache/_%lu.json",process_id());
    snprintf(hdr,sizeof hdr,"data/cache/_%lu.headers",process_id());
    snprintf(out,sizeof out,"data/cache/_%lu.sse",process_id());
    snprintf(headers,sizeof headers,"Content-Type: application/json\nAuthorization: Bearer %s\n",key);
    int rc=0;
    if (write_text(req,body) && write_text(hdr,headers) && !ai_cancelled() &&
        transfer(hdr,req,out) && !ai_cancelled()) {
        FILE *f=fopen(out,"rb");
        if (f) { rc=ai_read_stream(f,reply); fclose(f); }
    }
    remove(hdr); remove(req); remove(out);
    return rc;
}
