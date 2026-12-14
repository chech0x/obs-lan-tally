#define _DARWIN_C_SOURCE
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <netinet/tcp_fsm.h>
#include <poll.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/proc_info.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>
#include "tally-ipc.h"

static const char magic[8]={'T','A','L','L','Y','I','P','1'};
enum { PROBE=1, STOP_SERVICE=2, ACCEPT=3 };
struct packet { char magic[8]; uint8_t nonce[16]; uint32_t command; };
struct tally_ipc {
    int listener, lock;
    bool bound, started;
    atomic_bool quit;
    pthread_t thread;
    struct sockaddr_un address;
    uint8_t nonce[16];
    tally_ipc_stop_cb callback;
    void *user;
};

/* This never listens on the network. Only the current user's private Darwin
   temp directory may host control sockets, and owner/mode are checked again. */
static bool endpoint(uint16_t port, bool create, struct sockaddr_un *address){
    char temp[256], dir[256];
    size_t n=confstr(_CS_DARWIN_USER_TEMP_DIR,temp,sizeof temp);
    if(!n||n>sizeof temp||temp[0]!='/')return false;
    int k=snprintf(dir,sizeof dir,"%s%sobs-tally",temp,temp[strlen(temp)-1]=='/'?"":"/");
    if(k<0||(size_t)k>=sizeof dir)return false;
    struct stat st;
    if(lstat(temp,&st)||!S_ISDIR(st.st_mode)||st.st_uid!=geteuid()||(st.st_mode&0077))return false;
    if(create&&mkdir(dir,0700)&&errno!=EEXIST)return false;
    if(lstat(dir,&st)||!S_ISDIR(st.st_mode)||st.st_uid!=geteuid()||(st.st_mode&0077))return false;
    *address=(struct sockaddr_un){.sun_family=AF_UNIX};
    k=snprintf(address->sun_path,sizeof address->sun_path,"%s/%u",dir,(unsigned)port);
    if(k<0||(size_t)k>=sizeof address->sun_path)return false;
    address->sun_len=(uint8_t)(offsetof(struct sockaddr_un,sun_path)+(size_t)k+1);
    return true;
}
static bool configure(int fd){
    int on=1;
    return fcntl(fd,F_SETFD,FD_CLOEXEC)==0&&fcntl(fd,F_SETFL,O_NONBLOCK)==0&&
        setsockopt(fd,SOL_SOCKET,SO_NOSIGPIPE,&on,sizeof on)==0;
}
static pid_t peer_pid(int fd){
    uid_t uid; gid_t gid; pid_t pid=0; socklen_t size=sizeof pid;
    if(getpeereid(fd,&uid,&gid)||uid!=geteuid()||
        getsockopt(fd,SOL_LOCAL,LOCAL_PEERPID,&pid,&size)||size!=sizeof pid||
        pid<=0||pid==getpid())return 0;
    return pid;
}
static bool owns_listener(pid_t pid,uint32_t addr,uint16_t port){
    int cap=proc_pidinfo(pid,PROC_PIDLISTFDS,0,NULL,0);
    if(cap<=0||cap>1024*1024)return false;
    cap+=(int)(16*sizeof(struct proc_fdinfo));
    struct proc_fdinfo *fds=malloc((size_t)cap);
    if(!fds)return false;
    int used=proc_pidinfo(pid,PROC_PIDLISTFDS,0,fds,cap);
    bool verified=false;
    if(used>0&&used<cap){
        for(size_t i=0;i<(size_t)used/sizeof *fds;i++){
            if(fds[i].proc_fdtype!=PROX_FDTYPE_SOCKET)continue;
            struct socket_fdinfo info={0};
            if(proc_pidfdinfo(pid,fds[i].proc_fd,PROC_PIDFDSOCKETINFO,&info,(int)sizeof info)!=(int)sizeof info)
                continue;
            const struct socket_info *s=&info.psi;
            const struct tcp_sockinfo *t=&s->soi_proto.pri_tcp;
            if(s->soi_family==AF_INET&&s->soi_kind==SOCKINFO_TCP&&t->tcpsi_state==TCPS_LISTEN&&
               t->tcpsi_ini.insi_lport==(int)htons(port)&&
               t->tcpsi_ini.insi_laddr.ina_46.i46a_addr4.s_addr==htonl(addr)){
                verified=true;break;
            }
        }
    }
    free(fds);
    return verified;
}
static uint64_t clock_ms(void){
    struct timespec ts;
    if(clock_gettime(CLOCK_MONOTONIC,&ts))return 0;
    return (uint64_t)ts.tv_sec*1000+(uint64_t)ts.tv_nsec/1000000;
}
static bool ready(int fd,short events,uint64_t deadline){
    for(;;){
        uint64_t now=clock_ms();
        if(now>=deadline)return false;
        struct pollfd p={.fd=fd,.events=events};
        int rc=poll(&p,1,(int)(deadline-now));
        if(rc<0&&errno==EINTR)continue;
        return rc>0&&(p.revents&events)!=0;
    }
}
static bool transfer(int fd,void *buf,size_t size,bool writing,uint64_t deadline){
    size_t done=0;
    while(done<size&&ready(fd,writing?POLLOUT:POLLIN,deadline)){
        char *ptr=(char *)buf+done;
        ssize_t n=writing?send(fd,ptr,size-done,0):recv(fd,ptr,size-done,0);
        if(n>0)done+=(size_t)n;
        else if(n==0||(errno!=EINTR&&errno!=EAGAIN&&errno!=EWOULDBLOCK))return false;
    }
    return done==size;
}
static void *serve(void *arg){
    struct tally_ipc *s=arg;
    while(!atomic_load(&s->quit)){
        if(!ready(s->listener,POLLIN,clock_ms()+100))continue;
        int fd=accept(s->listener,NULL,NULL);
        if(fd<0)continue;
        bool stop=false;
        uint64_t deadline=clock_ms()+300;
        struct packet req={0},reply={0};
        if(configure(fd)&&peer_pid(fd)&&transfer(fd,&req,sizeof req,false,deadline)&&
           memcmp(req.magic,magic,sizeof magic)==0){
            const uint32_t command=ntohl(req.command);
            stop=command==STOP_SERVICE&&memcmp(req.nonce,s->nonce,sizeof s->nonce)==0;
            if(command==PROBE||stop){
                memcpy(reply.magic,magic,sizeof magic);
                memcpy(reply.nonce,s->nonce,sizeof reply.nonce);
                reply.command=htonl(ACCEPT);
                if(!transfer(fd,&reply,sizeof reply,true,deadline))stop=false;
            }
        }
        close(fd);
        if(stop&&!atomic_load(&s->quit)){s->callback(s->user);break;}
    }
    return NULL;
}
struct tally_ipc *tally_ipc_open(uint16_t port,tally_ipc_stop_cb fn,void *user){
    if(!port||!fn)return NULL;
    struct tally_ipc *s=calloc(1,sizeof *s);
    if(!s)return NULL;
    s->listener=-1;s->lock=-1;
    atomic_init(&s->quit,false);
    if(!endpoint(port,true,&s->address))goto failed;
    char lock_path[sizeof s->address.sun_path+8];
    snprintf(lock_path,sizeof lock_path,"%s.lock",s->address.sun_path);
    s->lock=open(lock_path,O_RDWR|O_CREAT|O_CLOEXEC|O_NOFOLLOW,0600);
    struct stat st;
    if(s->lock<0||fstat(s->lock,&st)||!S_ISREG(st.st_mode)||st.st_uid!=geteuid()||
       (st.st_mode&0077)||st.st_nlink!=1||flock(s->lock,LOCK_EX|LOCK_NB))goto failed;
    /* Serialise cleanup of a stale endpoint, without touching an unknown file. */
    if(lstat(s->address.sun_path,&st)==0){
        if(!S_ISSOCK(st.st_mode)||st.st_uid!=geteuid()||unlink(s->address.sun_path))goto failed;
    }else if(errno!=ENOENT)goto failed;
    s->listener=socket(AF_UNIX,SOCK_STREAM,0);
    if(s->listener<0||!configure(s->listener)||
       bind(s->listener,(const struct sockaddr *)&s->address,s->address.sun_len))goto failed;
    s->bound=true;
    if(chmod(s->address.sun_path,0600)||listen(s->listener,4))goto failed;
    arc4random_buf(s->nonce,sizeof s->nonce);
    s->callback=fn;s->user=user;
    if(pthread_create(&s->thread,NULL,serve,s))goto failed;
    s->started=true;
    return s;
failed:
    tally_ipc_close(s);
    return NULL;
}
void tally_ipc_close(struct tally_ipc *s){
    if(!s)return;
    atomic_store(&s->quit,true);
    if(s->started)pthread_join(s->thread,NULL);
    if(s->listener>=0)close(s->listener);
    if(s->bound)unlink(s->address.sun_path);
    if(s->lock>=0)close(s->lock);
    free(s);
}
static bool exchange(uint32_t addr,uint16_t port,uint32_t command,const struct tally_peer *expected,struct tally_peer *out){
    struct sockaddr_un address;
    struct stat st;
    if(!addr||!port||!endpoint(port,false,&address)||lstat(address.sun_path,&st)||
       !S_ISSOCK(st.st_mode)||st.st_uid!=geteuid()||(st.st_mode&0077))return false;
    int fd=socket(AF_UNIX,SOCK_STREAM,0);
    if(fd<0)return false;
    bool ok=false;
    uint64_t deadline=clock_ms()+400;
    if(!configure(fd))goto finish;
    if(connect(fd,(const struct sockaddr *)&address,address.sun_len)){
        if(errno!=EINPROGRESS||!ready(fd,POLLOUT,deadline))goto finish;
        int error; socklen_t size=sizeof error;
        if(getsockopt(fd,SOL_SOCKET,SO_ERROR,&error,&size)||error)goto finish;
    }
    pid_t pid=peer_pid(fd);
    if(!pid||(expected&&expected->pid!=pid)||!owns_listener(pid,addr,port))goto finish;
    struct packet req={0},reply={0};
    memcpy(req.magic,magic,sizeof magic);req.command=htonl(command);
    if(expected)memcpy(req.nonce,expected->nonce,sizeof req.nonce);
    if(!transfer(fd,&req,sizeof req,true,deadline)||!transfer(fd,&reply,sizeof reply,false,deadline)||
        memcmp(reply.magic,magic,sizeof magic)||ntohl(reply.command)!=ACCEPT||
        (expected&&memcmp(expected->nonce,reply.nonce,sizeof reply.nonce)))goto finish;
    if(out){out->pid=pid;memcpy(out->nonce,reply.nonce,sizeof out->nonce);}
    ok=true;
finish:
    close(fd);
    return ok;
}
bool tally_ipc_probe(uint32_t addr,uint16_t port,struct tally_peer *peer){
    return peer&&exchange(addr,port,PROBE,NULL,peer);
}
bool tally_ipc_request_stop(uint32_t addr,uint16_t port,const struct tally_peer *peer){
    return peer&&exchange(addr,port,STOP_SERVICE,peer,NULL);
}
