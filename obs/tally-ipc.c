#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <bcrypt.h>
#include <iphlpapi.h>
#include <sddl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tally-ipc.h"

static const char magic[8]={'T','A','L','L','Y','I','P','1'};
enum {PROBE=1, STOP_SERVICE=2, ACCEPT=3};
struct packet { char magic[8]; uint8_t nonce[16]; uint32_t command; };
struct tally_ipc {
    HANDLE pipe, quit, thread;
    uint8_t nonce[16];
    tally_ipc_stop_cb callback;
    void *user;
};
static bool context(HANDLE token,TOKEN_STATISTICS *stat){
    DWORD got=0;
    return GetTokenInformation(token,TokenStatistics,stat,sizeof *stat,&got)!=0;
}
static bool same_logon(DWORD pid){
    DWORD a=0,b=0;
    if(!ProcessIdToSessionId(GetCurrentProcessId(),&a)||!ProcessIdToSessionId(pid,&b)||a!=b)return false;
    HANDLE process=OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION,FALSE,pid);
    if(!process)return false;
    HANDLE m=NULL,other=NULL;
    TOKEN_STATISTICS self={0}, remote={0};
    bool ok=OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&m)&&OpenProcessToken(process,TOKEN_QUERY,&other)
            &&context(m,&self)&&context(other,&remote)
            &&self.AuthenticationId.HighPart==remote.AuthenticationId.HighPart
            &&self.AuthenticationId.LowPart==remote.AuthenticationId.LowPart;
    if(m)CloseHandle(m);
    if(other)CloseHandle(other);
    CloseHandle(process);
    return ok;
}
static LPWSTR current_sid(void){
    HANDLE token=NULL;
    if(!OpenProcessToken(GetCurrentProcess(),TOKEN_QUERY,&token))return NULL;
    DWORD needed=0;
    GetTokenInformation(token,TokenUser,NULL,0,&needed);
    if(!needed||needed>4096){CloseHandle(token);return NULL;}
    TOKEN_USER *info=calloc(1,needed);
    LPWSTR sid=NULL;
    if(info&&GetTokenInformation(token,TokenUser,info,needed,&needed))
        ConvertSidToStringSidW(info->User.Sid,&sid);
    free(info);
    CloseHandle(token);
    return sid;
}
static bool pipe_name(uint16_t port,wchar_t name[192],const wchar_t *sid){
    DWORD session;
    if(!ProcessIdToSessionId(GetCurrentProcessId(),&session))return false;
    return swprintf_s(name,192,L"\\\\.\\pipe\\OBS-LAN-TALLY.v1.%ls.%lu.%u",sid,session,port)>0;
}
static bool io_result(HANDLE pipe,OVERLAPPED *op,HANDLE quit,DWORD wait,DWORD *used){
    HANDLE events[2]={op->hEvent,quit};
    DWORD which=WaitForMultipleObjects(quit?2:1,events,FALSE,wait);
    if(which!=WAIT_OBJECT_0){
        CancelIoEx(pipe,op);
        (void)GetOverlappedResult(pipe,op,used,TRUE);
        return false;
    }
    return GetOverlappedResult(pipe,op,used,FALSE)!=0;
}
static bool transfer(HANDLE pipe,void *data,DWORD len,bool write,HANDLE quit){
    OVERLAPPED op={0};DWORD used=0;
    op.hEvent=CreateEventW(NULL,TRUE,FALSE,NULL);
    if(!op.hEvent)return false;
    BOOL ok=write?WriteFile(pipe,data,len,&used,&op):ReadFile(pipe,data,len,&used,&op);
    if(!ok&&GetLastError()==ERROR_IO_PENDING)ok=io_result(pipe,&op,quit,350,&used);
    CloseHandle(op.hEvent);
    return ok&&used==len;
}
static bool accept_pipe(HANDLE pipe,HANDLE quit){
    OVERLAPPED op={0};DWORD used=0;
    op.hEvent=CreateEventW(NULL,TRUE,FALSE,NULL);
    if(!op.hEvent)return false;
    BOOL ok=ConnectNamedPipe(pipe,&op);
    if(!ok){
        DWORD err=GetLastError();
        if(err==ERROR_PIPE_CONNECTED)ok=TRUE;
        else if(err==ERROR_IO_PENDING)ok=io_result(pipe,&op,quit,INFINITE,&used);
    }
    CloseHandle(op.hEvent);
    return ok!=0;
}
static DWORD WINAPI serve_pipe(void *arg){
    struct tally_ipc *s=arg;
    while(WaitForSingleObject(s->quit,0)==WAIT_TIMEOUT){
        if(!accept_pipe(s->pipe,s->quit)){
            if(WaitForSingleObject(s->quit,0)!=WAIT_TIMEOUT)break;
            DisconnectNamedPipe(s->pipe);
            Sleep(15);
            continue;
        }
        DWORD client=0;
        struct packet request={0},reply={0};
        bool do_stop=false;
        if(GetNamedPipeClientProcessId(s->pipe,&client)&&same_logon(client)
            &&transfer(s->pipe,&request,sizeof request,false,s->quit)&&memcmp(magic,request.magic,8)==0){
            bool probe=request.command==PROBE;
            bool stop=request.command==STOP_SERVICE&&memcmp(request.nonce,s->nonce,sizeof s->nonce)==0;
            if(probe||stop){
                memcpy(reply.magic,magic,sizeof magic);
                memcpy(reply.nonce,s->nonce,sizeof s->nonce);
                reply.command=ACCEPT;
                bool acknowledged=transfer(s->pipe,&reply,sizeof reply,true,s->quit);
                do_stop=acknowledged&&stop;
                // Keep the reply readable until the peer closes (bounded by transfer timeout).
                char discarded;
                (void)transfer(s->pipe,&discarded,1,false,s->quit);
            }
        }
        DisconnectNamedPipe(s->pipe);
        if(do_stop){
            s->callback(s->user);
            break;
        }
    }
    return 0;
}
struct tally_ipc *tally_ipc_open(uint16_t port,tally_ipc_stop_cb fn,void *user){
    if(!port||!fn)return NULL;
    struct tally_ipc *s=calloc(1,sizeof *s);
    if(!s)return NULL;
    s->pipe=INVALID_HANDLE_VALUE;
    if(BCryptGenRandom(NULL,s->nonce,sizeof s->nonce,BCRYPT_USE_SYSTEM_PREFERRED_RNG)!=0)goto failed;
    s->quit=CreateEventW(NULL,TRUE,FALSE,NULL);if(!s->quit)goto failed;
    wchar_t sddl[256],name[192];
    LPWSTR sid=current_sid();if(!sid)goto failed;
    bool named=pipe_name(port,name,sid)&&swprintf_s(sddl,256,L"D:P(A;;GA;;;%ls)",sid)>0;
    LocalFree(sid);
    if(!named)goto failed;
    PSECURITY_DESCRIPTOR sd=NULL;
    if(!ConvertStringSecurityDescriptorToSecurityDescriptorW(sddl,SDDL_REVISION_1,&sd,NULL))goto failed;
    SECURITY_ATTRIBUTES sa={sizeof sa,sd,FALSE};
    s->pipe=CreateNamedPipeW(name,PIPE_ACCESS_DUPLEX|FILE_FLAG_OVERLAPPED|FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_MESSAGE|PIPE_READMODE_MESSAGE|PIPE_WAIT|PIPE_REJECT_REMOTE_CLIENTS,1,256,256,0,&sa);
    LocalFree(sd);
    if(s->pipe==INVALID_HANDLE_VALUE)goto failed;
    s->callback=fn;s->user=user;
    s->thread=CreateThread(NULL,0,serve_pipe,s,0,NULL);
    if(!s->thread)goto failed;
    return s;
failed:
    tally_ipc_close(s);
    return NULL;
}
void tally_ipc_close(struct tally_ipc *s){
    if(!s)return;
    if(s->quit)SetEvent(s->quit);
    if(s->thread){WaitForSingleObject(s->thread,INFINITE);CloseHandle(s->thread);}
    if(s->pipe!=INVALID_HANDLE_VALUE)CloseHandle(s->pipe);
    if(s->quit)CloseHandle(s->quit);
    SecureZeroMemory(s->nonce,sizeof s->nonce);
    free(s);
}
static DWORD socket_owner(uint32_t addr,uint16_t port){
    DWORD size=0;
    if(GetExtendedTcpTable(NULL,&size,FALSE,AF_INET,TCP_TABLE_OWNER_PID_LISTENER,0)!=ERROR_INSUFFICIENT_BUFFER
        || !size||size>16*1024*1024)return 0;
    MIB_TCPTABLE_OWNER_PID *list=malloc(size);
    if(!list)return 0;
    DWORD pid=0;
    if(GetExtendedTcpTable(list,&size,FALSE,AF_INET,TCP_TABLE_OWNER_PID_LISTENER,0)==NO_ERROR){
        for(DWORD i=0;i<list->dwNumEntries;i++){
            MIB_TCPROW_OWNER_PID *line=list->table+i;
            if(line->dwLocalAddr==htonl(addr)&&ntohs((USHORT)line->dwLocalPort)==port){
                if(pid&&pid!=line->dwOwningPid){pid=0;break;}
                pid=line->dwOwningPid;
            }
        }
    }
    free(list);
    return pid;
}
static bool exchange(uint32_t addr,uint16_t port,uint32_t command,const struct tally_peer *expected,struct tally_peer *got){
    DWORD pid=socket_owner(addr,port);
    if(!pid||pid==GetCurrentProcessId()||(expected&&expected->pid!=pid)||!same_logon(pid))return false;
    wchar_t name[192];
    LPWSTR sid=current_sid();
    if(!sid)return false;
    bool name_ok=pipe_name(port,name,sid);
    LocalFree(sid);
    if(!name_ok)return false;
    HANDLE pipe=CreateFileW(name,GENERIC_READ|GENERIC_WRITE,0,NULL,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,NULL);
    if(pipe==INVALID_HANDLE_VALUE&&GetLastError()==ERROR_PIPE_BUSY&&WaitNamedPipeW(name,400))
        pipe=CreateFileW(name,GENERIC_READ|GENERIC_WRITE,0,NULL,OPEN_EXISTING,FILE_FLAG_OVERLAPPED,NULL);
    if(pipe==INVALID_HANDLE_VALUE)return false;
    DWORD actual=0, mode=PIPE_READMODE_MESSAGE;
    bool verified=GetNamedPipeServerProcessId(pipe,&actual)&&actual==pid&&same_logon(actual)
                  &&SetNamedPipeHandleState(pipe,&mode,NULL,NULL);
    bool ok=false;
    if(verified){
        struct packet request={0},reply={0};
        memcpy(request.magic,magic,sizeof magic);
        request.command=command;
        if(expected)memcpy(request.nonce,expected->nonce,sizeof request.nonce);
        if(transfer(pipe,&request,sizeof request,true,NULL)&&transfer(pipe,&reply,sizeof reply,false,NULL)
          &&memcmp(reply.magic,magic,sizeof magic)==0&&reply.command==ACCEPT
          &&(!expected||memcmp(expected->nonce,reply.nonce,sizeof reply.nonce)==0)){
            if(got){got->pid=pid;memcpy(got->nonce,reply.nonce,sizeof got->nonce);}
            ok=true;
        }
    }
    CloseHandle(pipe);
    return ok;
}
bool tally_ipc_probe(uint32_t addr,uint16_t port,struct tally_peer *peer){
    return peer&&exchange(addr,port,PROBE,NULL,peer);
}
bool tally_ipc_request_stop(uint32_t addr,uint16_t port,const struct tally_peer *peer){
    return peer&&exchange(addr,port,STOP_SERVICE,peer,NULL);
}
