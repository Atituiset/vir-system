#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <fcntl.h>

#define MAX_PROXIES 64
#define BUF_SIZE 16384

struct proxy_cfg {
    char host[256];
    int port;
    int local_port;
    int active;
};

static struct proxy_cfg proxies[MAX_PROXIES];
static int proxy_count = 0;

static int connect_tcp(const char* host, int port) {
    struct hostent* he = gethostbyname(host);
    if (!he) return -1;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    memcpy(&addr.sin_addr, he->h_addr_list[0], he->h_length);
    if (connect(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        close(fd); return -1;
    }
    return fd;
}

static int socks5_handshake(int fd) {
    if (send(fd, "\x05\x01\x00", 3, 0) != 3) return -1;
    char buf[2];
    if (recv(fd, buf, 2, 0) != 2) return -1;
    return (buf[0] == 0x05 && buf[1] == 0x00) ? 0 : -1;
}

static int socks5_connect(int fd, const char* dst_host, int dst_port) {
    struct hostent* he = gethostbyname(dst_host);
    if (!he) return -1;
    unsigned char req[10];
    req[0] = 0x05; req[1] = 0x01; req[2] = 0x00; req[3] = 0x01;
    memcpy(&req[4], he->h_addr_list[0], 4);
    req[8] = (dst_port >> 8) & 0xFF;
    req[9] = dst_port & 0xFF;
    if (send(fd, req, 10, 0) != 10) return -1;
    char resp[10];
    if (recv(fd, resp, 10, 0) != 10) return -1;
    return (resp[1] == 0x00) ? 0 : -1;
}

static void* relay_thread(void* arg) {
    int* fds = arg;
    int a = fds[0], b = fds[1];
    free(fds);
    char buf[BUF_SIZE];
    fd_set rfds;
    int maxfd = a > b ? a : b;
    while (1) {
        FD_ZERO(&rfds);
        FD_SET(a, &rfds); FD_SET(b, &rfds);
        if (select(maxfd + 1, &rfds, NULL, NULL, NULL) < 0) break;
        if (FD_ISSET(a, &rfds)) {
            int n = recv(a, buf, sizeof(buf), 0);
            if (n <= 0) break;
            send(b, buf, n, 0);
        }
        if (FD_ISSET(b, &rfds)) {
            int n = recv(b, buf, sizeof(buf), 0);
            if (n <= 0) break;
            send(a, buf, n, 0);
        }
    }
    close(a); close(b);
    return NULL;
}

static int handle_client(int client_fd, struct proxy_cfg* proxy) {
    char buf[256];
    int n = recv(client_fd, buf, 2, 0);
    if (n < 2) return -1;
    int nmethods = buf[1];
    recv(client_fd, buf, nmethods, 0);
    send(client_fd, "\x05\x00", 2, 0);

    n = recv(client_fd, buf, 4, 0);
    if (n < 4 || buf[1] != 0x01) {
        send(client_fd, "\x05\x07\x00\x01\x00\x00\x00\x00\x00\x00", 10, 0);
        return -1;
    }

    char dst_host[256];
    int dst_port;
    if (buf[3] == 0x01) {
        unsigned char ip[4];
        recv(client_fd, ip, 4, 0);
        sprintf(dst_host, "%d.%d.%d.%d", ip[0], ip[1], ip[2], ip[3]);
        unsigned char p[2];
        recv(client_fd, p, 2, 0);
        dst_port = (p[0] << 8) | p[1];
    } else if (buf[3] == 0x03) {
        unsigned char len;
        recv(client_fd, &len, 1, 0);
        recv(client_fd, dst_host, len, 0);
        dst_host[len] = '\0';
        unsigned char p[2];
        recv(client_fd, p, 2, 0);
        dst_port = (p[0] << 8) | p[1];
    } else {
        send(client_fd, "\x05\x08\x00\x01\x00\x00\x00\x00\x00\x00", 10, 0);
        return -1;
    }

    int upstream = connect_tcp(proxy->host, proxy->port);
    if (upstream < 0) {
        send(client_fd, "\x05\x05\x00\x01\x00\x00\x00\x00\x00\x00", 10, 0);
        return -1;
    }

    if (socks5_handshake(upstream) < 0 || socks5_connect(upstream, dst_host, dst_port) < 0) {
        close(upstream);
        send(client_fd, "\x05\x05\x00\x01\x00\x00\x00\x00\x00\x00", 10, 0);
        return -1;
    }

    send(client_fd, "\x05\x00\x00\x01\x00\x00\x00\x00\x00\x00", 10, 0);

    int* fds = malloc(sizeof(int) * 2);
    fds[0] = client_fd; fds[1] = upstream;
    pthread_t tid;
    pthread_create(&tid, NULL, relay_thread, fds);
    pthread_detach(tid);
    return 0;
}

static void* listener_thread(void* arg) {
    struct proxy_cfg* p = arg;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(p->local_port);
    bind(fd, (struct sockaddr*)&addr, sizeof(addr));
    listen(fd, 32);

    printf("[proxy] 127.0.0.1:%d -> socks5://%s:%d\n", p->local_port, p->host, p->port);

    while (p->active) {
        int client = accept(fd, NULL, NULL);
        if (client < 0) continue;
        handle_client(client, p);
    }
    close(fd);
    return NULL;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <proxy-config>\n", argv[0]);
        fprintf(stderr, "Config format: host:port (one per line, SOCKS5 no-auth)\n");
        fprintf(stderr, "Example:\n  1.2.3.4:1080\n  proxy.example.com:8080\n");
        return 1;
    }

    FILE* f = fopen(argv[1], "r");
    if (!f) { perror("fopen"); return 1; }

    char line[256];
    int base = 1081;
    while (fgets(line, sizeof(line), f) && proxy_count < MAX_PROXIES) {
        line[strcspn(line, "\n")] = '\0';
        if (line[0] == '\0' || line[0] == '#') continue;
        char* c = strrchr(line, ':');
        if (!c) continue;
        *c = '\0';
        strncpy(proxies[proxy_count].host, line, 255);
        proxies[proxy_count].port = atoi(c + 1);
        proxies[proxy_count].local_port = base + proxy_count;
        proxies[proxy_count].active = 1;
        proxy_count++;
    }
    fclose(f);

    if (proxy_count == 0) {
        fprintf(stderr, "No proxies loaded.\n");
        return 1;
    }

    printf("[proxy-pool] %d proxies loaded, local ports %d-%d\n",
           proxy_count, base, base + proxy_count - 1);
    printf("[proxy-pool] Press Ctrl+C to stop.\n");

    pthread_t tids[MAX_PROXIES];
    for (int i = 0; i < proxy_count; i++) {
        pthread_create(&tids[i], NULL, listener_thread, &proxies[i]);
    }
    for (int i = 0; i < proxy_count; i++) {
        pthread_join(tids[i], NULL);
    }
    return 0;
}
