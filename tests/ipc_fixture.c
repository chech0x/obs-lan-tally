#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include "../obs/tally-ipc.h"
#include "../obs/tally-conflict.h"

static HANDLE stopped;
static void stop_service(void *unused){(void)unused;SetEvent(stopped);}
static SOCKET listener(uint16_t port,uint16_t *started){
    SOCKET s=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);
    if(s==INVALID_SOCKET)return s;
    const BOOL exclusive=TRUE;setsockopt(s,SOL_SOCKET,SO_EXCLUSIVEADDRUSE,(const char*)&exclusive,sizeof exclusive);
    struct sockaddr_in b={0};b.sin_family=AF_INET;b.sin_addr.S_un.S_addr=htonl(INADDR_LOOPBACK);b.sin_port=htons(port);
    if(bind(s,(struct sockaddr*)&b,sizeof b)!=0||listen(s,2)!=0){closesocket(s);return INVALID_SOCKET;}
    int size=sizeof b;
    if(getsockname(s,(struct sockaddr*)&b,&size)!=0){closesocket(s);return INVALID_SOCKET;}
    *started=ntohs(b.sin_port);return s;
}
int main(int argc,char **argv){
    if(argc==2&&strcmp(argv[1],"choices")==0){
        if(tally_conflict_decide(true,TALLY_REUSE)!=TALLY_REUSE)return 20;
        if(tally_conflict_decide(false,TALLY_REUSE)!=TALLY_CANCEL)return 21;
        if(tally_conflict_decide(true,TALLY_ALTERNATE)!=TALLY_ALTERNATE)return 22;
        if(tally_conflict_decide(false,TALLY_ALTERNATE)!=TALLY_ALTERNATE)return 23;
        if(tally_conflict_decide(true,TALLY_CANCEL)!=TALLY_CANCEL)return 24;
        if(tally_conflict_decide(false,TALLY_CANCEL)!=TALLY_CANCEL)return 25;
        puts("Port conflict unit: verified reuse, unrelated port protected, alternate and cancel.");return 0;
    }
    WSADATA w;if(WSAStartup(MAKEWORD(2,2),&w)!=0)return 1;
    if(argc>=2&&(strcmp(argv[1],"host")==0||strcmp(argv[1],"legacy")==0)){
        uint16_t p=0;SOCKET s=listener(0,&p);if(s==INVALID_SOCKET)return 2;
        stopped=CreateEventW(NULL,TRUE,FALSE,NULL);if(!stopped)return 3;
        struct tally_ipc *ipc=NULL;
        if(strcmp(argv[1],"host")==0){ipc=tally_ipc_open(p,stop_service,NULL);if(!ipc)return 4;}
        printf("TEST_PORT %u\n",p);fflush(stdout);
        if(WaitForSingleObject(stopped,18000)!=WAIT_OBJECT_0){tally_ipc_close(ipc);closesocket(s);CloseHandle(stopped);return 5;}
        tally_ipc_close(ipc);closesocket(s);CloseHandle(stopped);
        puts("OLD_SERVICE_STOPPED_APP_SURVIVES");fflush(stdout);
        (void)getchar();WSACleanup();return 0;
    }
    if(argc!=4)return 6;
    const uint16_t port=(uint16_t)atoi(argv[2]);const DWORD pid=(DWORD)strtoul(argv[3],NULL,10);
    struct tally_peer peer={0};
    const bool verified=tally_ipc_probe(INADDR_LOOPBACK,port,&peer);
    if(strcmp(argv[1],"legacy-check")==0)return verified?10:0;
    if(!verified||peer.pid!=pid)return 7;
    if(strcmp(argv[1],"cancel")==0)return 0;  /* Do not send STOP. */
    if(strcmp(argv[1],"wrong-nonce")==0){peer.nonce[0]^=1;return tally_ipc_request_stop(INADDR_LOOPBACK,port,&peer)?9:0;}
    if(strcmp(argv[1],"other-pid")==0){peer.pid++;return tally_ipc_request_stop(INADDR_LOOPBACK,port,&peer)?11:0;}
    if(strcmp(argv[1],"stop")!=0)return 8;
    return tally_ipc_request_stop(INADDR_LOOPBACK,port,&peer)?0:12;
}
