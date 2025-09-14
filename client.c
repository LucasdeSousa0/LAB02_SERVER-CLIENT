// habilita POSIX 2001 (addrinfo) e GNU (tm_gmtoff/timezone como fallback)
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200112L
#endif
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <strings.h> 
#include <sys/types.h>
#include <sys/socket.h>
#include <netdb.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <time.h>

#define BUF 8192

static void die(const char* m){ perror(m); exit(1); }


static ssize_t read_line(int fd, char* buf, size_t cap){
    size_t i=0; char c;
    while(i+1<cap){
        ssize_t r=read(fd,&c,1);
        if(r==0) break;
        if(r<0){ if(errno==EINTR) continue; return -1; }
        if(c=='\n'){ buf[i]=0; return (ssize_t)i; }
        buf[i++]=c;
    }
    buf[i]=0; return (ssize_t)i;
}


static int recv_n(int fd, void* buf, size_t n){
    size_t got=0; char* p=(char*)buf;
    while(got<n){
        ssize_t r=read(fd,p+got,n-got);
        if(r<0){ if(errno==EINTR) continue; return -1; }
        if(r==0) return -1;
        got+=(size_t)r;
    }
    return 0;
}


static int local_utc_offset_hours(void){
    time_t now = time(NULL);
    struct tm lt;
    localtime_r(&now, &lt);
#if defined(__USE_BSD) || defined(__USE_GNU)
    long off_sec = lt.tm_gmtoff;
#else
    extern long timezone;  /* segundos a Oeste de UTC */
    tzset();
    long off_sec = -timezone;       /* converte para Leste de UTC */
    if (lt.tm_isdst > 0) off_sec += 3600;  /* horário de verão */
#endif
    int hours = (int)(off_sec / 3600);
    return hours;
}

static int connect_tcp(const char* host, const char* port){
    struct addrinfo hints, *res=0;
    memset(&hints,0,sizeof(hints));
    hints.ai_family=AF_INET;        // IPv4
    hints.ai_socktype=SOCK_STREAM;  // TCP

    int rc=getaddrinfo(host,port,&hints,&res);
    if(rc!=0){
        fprintf(stderr,"getaddrinfo: %s\n",gai_strerror(rc));
        exit(1);
    }
    int s=socket(res->ai_family,res->ai_socktype,res->ai_protocol);
    if(s<0) die("socket");
    if(connect(s,res->ai_addr,res->ai_addrlen)<0) die("connect");
    freeaddrinfo(res);
    return s;
}


static void cmd_MyGet(int s, const char* path, int utc_offset_hours){
    dprintf(s, "MyGet %s %d\n", path, utc_offset_hours);

    char line[256];
    if(read_line(s,line,sizeof(line))<=0) die("no response");

    if(!strncmp(line,"OK ",3)){
        long long size = atoll(line+3);

        char buf[BUF];
        long long left=size;
        while(left>0){
            size_t chunk = (left>BUF)?BUF:(size_t)left;
            if(recv_n(s,buf,chunk)<0) die("recv data");
            if (fwrite(buf,1,chunk,stdout) != chunk) die("fwrite");
            left -= chunk;
        }
    }
    else if(!strncmp(line,"ERR ",4)){
        fprintf(stderr,"[client] server error: %s\n", line);
        exit(2);
    }
    else{
        fprintf(stderr,"[client] unexpected: %s\n", line);
        exit(2);
    }
}

static void cmd_MyLastAccess(int s){
    dprintf(s,"MyLastAccess\n");
    char line[256];
    if(read_line(s,line,sizeof(line))<=0) die("no response");

    if(!strncmp(line,"LASTACCESS ",11) || !strncmp(line,"LastAccess ",11)){
        printf("%s\n", line);
    } else if(!strncmp(line,"ERR ",4)){
        fprintf(stderr,"[client] server error: %s\n", line);
        exit(2);
    } else {
        fprintf(stderr,"[client] unexpected: %s\n", line);
        exit(2);
    }
}

static void cmd_MyLastCall(int s){
    dprintf(s,"MyLastCall\n");
    char line[256];
    if(read_line(s,line,sizeof(line))<=0) die("no response");

    printf("%s\n", line);
}


int main(int argc, char** argv){
    if (argc < 4 || argc > 5) {
        fprintf(stderr,
            "Uso:\n"
            "  %s <host> <port> MyGet <path>\n"
            "  %s <host> <port> MyLastAccess\n"
            "  %s <host> <port> MyLastCall\n",
            argv[0], argv[0], argv[0]);
        return 1;
    }

    const char* host = argv[1];
    const char* port = argv[2];
    int s = connect_tcp(host, port);

    if (!strcasecmp(argv[3], "MyGet")) {
        if (argc < 5) { fprintf(stderr, "Faltou <path>\n"); return 1; }
        const char* path = argv[4];
        int utc_off = local_utc_offset_hours();
        cmd_MyGet(s, path, utc_off);

    } else if (!strcasecmp(argv[3], "MyLastAccess")) {
        cmd_MyLastAccess(s);

    } else if (!strcasecmp(argv[3], "MyLastCall")) {
        cmd_MyLastCall(s);

    } else {
        fprintf(stderr, "Comando invalido: %s (use MyGet|MyLastAccess|MyLastCall)\n", argv[3]);
        return 1;
    }

    close(s);
    return 0;
}

