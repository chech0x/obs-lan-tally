#define _DARWIN_C_SOURCE
#include <arpa/inet.h>
#include <assert.h>
#include <poll.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include "tally-ipc.h"
#include "tally-conflict.h"

static atomic_int calls;
static void stopped(void *user){(void)user;atomic_fetch_add(&calls,1);}
static uint16_t occupied(int *fd){
    struct sockaddr_in addr={.sin_len=sizeof addr,.sin_family=AF_INET,.sin_addr={htonl(INADDR_LOOPBACK)}};
    socklen_t len=sizeof addr;
    *fd=socket(AF_INET,SOCK_STREAM,0);
    assert(*fd>=0&&bind(*fd,(struct sockaddr *)&addr,len)==0&&listen(*fd,3)==0);
    assert(getsockname(*fd,(struct sockaddr *)&addr,&len)==0);
    return ntohs(addr.sin_port);
}
static void signal_pipe(int fd){assert(write(fd,"x",1)==1);}
static void wait_pipe(int fd){
    struct pollfd poller={.fd=fd,.events=POLLIN};
    char byte;
    assert(poll(&poller,1,4000)==1&&read(fd,&byte,1)==1&&byte=='x');
}
static void known(void){
    int tcp=-1, up[2], down[2], quit[2];
    uint16_t port=occupied(&tcp);
    assert(pipe(up)==0&&pipe(down)==0&&pipe(quit)==0);
    pid_t child=fork();assert(child>=0);
    if(!child){
        close(up[0]);close(down[0]);close(quit[1]);
        struct tally_ipc *s=tally_ipc_open(port,stopped,NULL);
        assert(s);signal_pipe(up[1]);
        for(int i=0;i<250&&atomic_load(&calls)==0;i++)usleep(10000);
        assert(atomic_load(&calls)==1);
        close(tcp);tally_ipc_close(s);signal_pipe(down[1]);
        wait_pipe(quit[0]);_exit(0);
    }
    close(tcp);close(up[1]);close(down[1]);close(quit[0]);wait_pipe(up[0]);
    struct tally_peer peer={0},bad={0};
    assert(!tally_ipc_probe(INADDR_LOOPBACK+1,port,&peer));
    assert(tally_ipc_probe(INADDR_LOOPBACK,port,&peer)&&peer.pid==child);
    bad=peer;bad.pid=getpid();
    assert(!tally_ipc_request_stop(INADDR_LOOPBACK,port,&bad));
    bad=peer;bad.nonce[0]^=1;
    assert(!tally_ipc_request_stop(INADDR_LOOPBACK,port,&bad));
    assert(tally_ipc_probe(INADDR_LOOPBACK,port,&peer));
    assert(tally_ipc_request_stop(INADDR_LOOPBACK,port,&peer));
    wait_pipe(down[0]);assert(kill(child,0)==0);
    assert(!tally_ipc_request_stop(INADDR_LOOPBACK,port,&peer));
    tcp=socket(AF_INET,SOCK_STREAM,0);assert(tcp>=0);
    struct sockaddr_in addr={.sin_len=sizeof addr,.sin_family=AF_INET,.sin_port=htons(port),.sin_addr={htonl(INADDR_LOOPBACK)}};
    assert(bind(tcp,(struct sockaddr *)&addr,sizeof addr)==0);close(tcp);
    signal_pipe(quit[1]);int status;
    assert(waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
    close(up[0]);close(down[0]);close(quit[1]);
}
static void unrelated(void){
    int tcp=-1, up[2], quit[2];
    uint16_t port=occupied(&tcp);
    struct tally_peer peer={0};
    assert(!tally_ipc_probe(INADDR_LOOPBACK,port,&peer));
    assert(tally_conflict_decide(false,TALLY_REUSE)==TALLY_CANCEL);
    assert(tally_conflict_decide(false,TALLY_ALTERNATE)==TALLY_ALTERNATE);
    assert(pipe(up)==0&&pipe(quit)==0);
    pid_t child=fork();assert(child>=0);
    if(!child){
        close(tcp);close(up[0]);close(quit[1]);
        struct tally_ipc *s=tally_ipc_open(port,stopped,NULL);
        assert(s);signal_pipe(up[1]);wait_pipe(quit[0]);tally_ipc_close(s);
        assert(atomic_load(&calls)==0);_exit(0);
    }
    close(up[1]);close(quit[0]);wait_pipe(up[0]);
    // Even a real control endpoint cannot stop a process that does not own the exact listener.
    assert(!tally_ipc_probe(INADDR_LOOPBACK,port,&peer));
    peer.pid=child;assert(!tally_ipc_request_stop(INADDR_LOOPBACK,port,&peer));
    int client=socket(AF_INET,SOCK_STREAM,0);assert(client>=0);
    struct sockaddr_in addr={.sin_len=sizeof addr,.sin_family=AF_INET,.sin_port=htons(port),.sin_addr={htonl(INADDR_LOOPBACK)}};
    assert(connect(client,(struct sockaddr *)&addr,sizeof addr)==0);
    close(client);close(tcp);signal_pipe(quit[1]);int status;
    assert(waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
    close(up[0]);close(quit[1]);
}
int main(void){known();unrelated();return 0;}
