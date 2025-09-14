#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <time.h>
#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>

#define SERVER_PORT 12345
#define BUF_SIZE    4096
#define QUEUE_SIZE  10

typedef struct ClientState {
    uint32_t ip;
    time_t   last_access;
    int      utc_offset;
    struct ClientState *next;
} ClientState;

static ClientState *g_clients = NULL;
static pthread_mutex_t g_clients_mu = PTHREAD_MUTEX_INITIALIZER;

static void fatal(const char *msg) {
    perror(msg);
    exit(1);
}

static void trim_line(char *s) {
    size_t n = strlen(s);
    while (n && (s[n-1] == '\n' || s[n-1] == '\r' || s[n-1] == ' ' || s[n-1] == '\t')) {
        s[--n] = '\0';
    }
}

static void format_hhmm_client_utc(time_t t_utc, int utc_offset_h, char out[6]) {
    if (t_utc == 0) {
        snprintf(out, 6, "--:--");
        return;
    }
    time_t shifted = t_utc + (utc_offset_h * 3600);
    struct tm g;
    gmtime_r(&shifted, &g);
    snprintf(out, 6, "%02d:%02d", g.tm_hour, g.tm_min);
}

static ClientState* get_client_state(uint32_t ip) {
    pthread_mutex_lock(&g_clients_mu);
    for (ClientState *p = g_clients; p; p = p->next) {
        if (p->ip == ip) {
            pthread_mutex_unlock(&g_clients_mu);
            return p;
        }
    }
    ClientState *n = (ClientState*)calloc(1, sizeof(ClientState));
    if (!n) {
        pthread_mutex_unlock(&g_clients_mu);
        fatal("calloc");
    }
    n->ip = ip;
    n->last_access = 0;
    n->utc_offset  = 1000;
    n->next = g_clients;
    g_clients = n;
    pthread_mutex_unlock(&g_clients_mu);
    return n;
}

static int write_all(int fd, const void *buf, size_t n) {
    const char *p = (const char*)buf;
    size_t left = n;
    while (left > 0) {
        ssize_t w = write(fd, p, left);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (w == 0) {
            return -1;
        }
        p    += (size_t)w;
        left -= (size_t)w;
    }
    return 0;
}

typedef struct {
    int sockfd;
    struct sockaddr_in peer;
} ThreadArgs;

// Aqui está o socket de conexão entre um cliente e o servidor feito de forma paralela.
static void* client_thread(void *arg) {
    ThreadArgs *ta = (ThreadArgs*)arg;
    int sa = ta->sockfd;
    uint32_t ip = ta->peer.sin_addr.s_addr;
    free(ta);

    ClientState *st = get_client_state(ip);

    char buf[BUF_SIZE];
    int n = read(sa, buf, BUF_SIZE - 1);
    if (n <= 0) {
        close(sa);
        return NULL;
    }
    buf[n] = '\0';
    trim_line(buf);
    printf("[server] comando recebido: '%s'\n", buf);

    time_t now = time(NULL);
    
    // Aqui está os comandos que o servido realiza.
    // A dupla escolheu por fazer o enerramento da conexão manualmente.
    if (strncmp(buf, "MyLastCall", 10) == 0) {
        pthread_mutex_lock(&g_clients_mu);
        st->last_access = now;
        pthread_mutex_unlock(&g_clients_mu);
        printf("[server] MyLastCall processado para cliente %u\n", ip);

        // Envia uma linha para o cliente reconhecer a resposta.
        dprintf(sa, "OK LastCall\n");
        close(sa);
        printf("[server] conexão encerrada\n");
        return NULL;
    
    // Aqui tem a função de retorna o horário da última conexão do cliente com o servidor.
    // Pensando em uma aplicação global, pegamos o horario do servidor, corrigimos com o fuso UTC que o cliente mandou e devolvemos para o cliente com seu horário.
    // Usamos um UTC padrão caso o cliente não mande, mas esse erro também é tratado no cliente.
    } else if (strncmp(buf, "MyLastAccess", 12) == 0) {
        time_t last_copy;
        int utc_copy;

        pthread_mutex_lock(&g_clients_mu);
        last_copy = st->last_access;
        utc_copy  = st->utc_offset;
        pthread_mutex_unlock(&g_clients_mu);
        printf("[server] MyLastAccess respondido para cliente %u (utc_offset=%d)\n", ip, st->utc_offset);

        if (last_copy == 0) {
            dprintf(sa, "LASTACCESS --:--\n");
        } else {
            if (utc_copy == 1000) {
                struct tm g; gmtime_r(&last_copy, &g);
                dprintf(sa, "LASTACCESS %02d:%02d\n", g.tm_hour, g.tm_min);
            } else {
                char hhmm[6];
                format_hhmm_client_utc(last_copy, utc_copy, hhmm);
                dprintf(sa, "LASTACCESS %s\n", hhmm);
            }
        }

        pthread_mutex_lock(&g_clients_mu);
        st->last_access = now;
        pthread_mutex_unlock(&g_clients_mu);

        close(sa);
        return NULL;

        // Aqui no get, o cliente manda tanto o arquivo que deseja acessar, quanto seu fuso UTC que será usado para calculo de hora.
        // Aqui tambpem tratamos erros como path vazio e erros de nomenclatura de path.
        // Em caso de encontrar o arquivo, temos um sinal de Ok e devolvemos o que está escrito no arquivo para o cliente.
    } else if (strncmp(buf, "MyGet ", 6) == 0) {
        char *p = buf + 6;
        while (*p == ' ' || *p == '\t') p++;

        char *path = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = '\0';

        while (*p == ' ' || *p == '\t') p++;
        if (*p != '\0') {
            char *end = NULL;
            errno = 0;
            long v = strtol(p, &end, 10);
            if (errno == 0 && end != p && v >= -12 && v <= 14) {
                pthread_mutex_lock(&g_clients_mu);
                st->utc_offset = (int)v;
                pthread_mutex_unlock(&g_clients_mu);
            }
        }
        printf("[server] MyGet solicitado: path='%s' utc_offset=%d\n", path, st->utc_offset);

        if (*path == '\0') {
            printf("[server] ERRO: arquivo '%s' não encontrado\n", path);
            dprintf(sa, "ERR Empty Request\n");
            pthread_mutex_lock(&g_clients_mu);
            st->last_access = now;
            pthread_mutex_unlock(&g_clients_mu);
            close(sa);
            return NULL;
        }

        int fd = open(path, O_RDONLY);
        if (fd < 0) {
            dprintf(sa, "ERR Not Found\n");
            pthread_mutex_lock(&g_clients_mu);
            st->last_access = now;
            pthread_mutex_unlock(&g_clients_mu);
            close(sa);
            return NULL;
        }

        off_t sz = lseek(fd, 0, SEEK_END);
        if (sz < 0) sz = 0;
        lseek(fd, 0, SEEK_SET);
        printf("[server] enviando arquivo '%s' (%lld bytes)\n", path, (long long)sz);
        dprintf(sa, "OK %lld\n", (long long)sz);

        while (1) {
            int bytes = read(fd, buf, BUF_SIZE);
            if (bytes <= 0) break;
            if (write_all(sa, buf, (size_t)bytes) < 0) break;
        }
        close(fd);

        pthread_mutex_lock(&g_clients_mu);
        st->last_access = now;
        pthread_mutex_unlock(&g_clients_mu);

        close(sa);
        return NULL;
        // Aqui fazemos o tratamento para os casos de quando o comando não está mapeado.
    } else {
        printf("[server] comando inválido recebido: '%s'\n", buf);
        dprintf(sa, "ERR Unknown Command\n");
        pthread_mutex_lock(&g_clients_mu);
        st->last_access = now;
        pthread_mutex_unlock(&g_clients_mu);
        close(sa);
        return NULL;
    }
}

int main(void) {
    int s, b, l, on = 1;
    struct sockaddr_in channel;
    printf("[server] rodando na porta %d...\n", SERVER_PORT);

    memset(&channel, 0, sizeof(channel));
    channel.sin_family = AF_INET;
    channel.sin_addr.s_addr = htonl(INADDR_ANY);
    channel.sin_port = htons(SERVER_PORT);

    s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s < 0) fatal("socket failed");
    if (setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (char *)&on, sizeof(on)) < 0)
        fatal("setsockopt SO_REUSEADDR");
    b = bind(s, (struct sockaddr *)&channel, sizeof(channel));
    if (b < 0) fatal("bind failed");
    l = listen(s, QUEUE_SIZE);
    if (l < 0) fatal("listen failed");

    while(1) {
        struct sockaddr_in peer;
        socklen_t peerlen = sizeof(peer);
        int sa = accept(s, (struct sockaddr *)&peer, &peerlen);
        char ipstr[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &peer.sin_addr, ipstr, sizeof(ipstr));
        printf("[server] conexão aceita de %s:%d\n", ipstr, ntohs(peer.sin_port));

        if (sa < 0) {
            perror("accept failed");
            continue;
        }

        ThreadArgs *ta = (ThreadArgs*)malloc(sizeof(ThreadArgs));
        if (!ta) {
            perror("malloc");
            close(sa);
            continue;
        }
        ta->sockfd = sa;
        ta->peer   = peer;

        pthread_t th;
        int rc = pthread_create(&th, NULL, client_thread, ta);
        if (rc != 0) {
            perror("pthread_create");
            close(sa);
            free(ta);
            continue;
        }
        pthread_detach(th);
    }

    return 0;
}