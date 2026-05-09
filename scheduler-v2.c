#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <stdarg.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/epoll.h>
#include <fcntl.h>
#include <time.h>
#include <pthread.h>
#include <sys/stat.h>
#include <errno.h>

#define MAX_EVENTS 64
#define MAX_CONTAINERS 256
#define SOCK_PATH  "/tmp/quota-sched.sock"
#define CGROUP_BASE "/sys/fs/cgroup"

struct container {
    int    fd;
    char   id[64];
    pid_t  init_pid;
    size_t quota;
    size_t used;
    int    active_tasks;
    int    alive;
    time_t last_beat;
};

static struct container containers[MAX_CONTAINERS];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static size_t global_mem = 0;

static int find_slot(void) {
    for (int i = 0; i < MAX_CONTAINERS; i++)
        if (!containers[i].alive) return i;
    return -1;
}

static int find_by_fd(int fd) {
    for (int i = 0; i < MAX_CONTAINERS; i++)
        if (containers[i].alive && containers[i].fd == fd) return i;
    return -1;
}

static int find_by_id(const char* id) {
    for (int i = 0; i < MAX_CONTAINERS; i++)
        if (containers[i].alive && strcmp(containers[i].id, id) == 0) return i;
    return -1;
}

static int cgroup_create(const char* name, pid_t pid) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", CGROUP_BASE, name);
    if (mkdir(path, 0755) < 0 && errno != EEXIST) {
        perror("mkdir cgroup");
        return -1;
    }
    snprintf(path, sizeof(path), "%s/%s/cgroup.procs", CGROUP_BASE, name);
    FILE* f = fopen(path, "w");
    if (!f) { perror("fopen cgroup.procs"); return -1; }
    fprintf(f, "%d\n", pid);
    fclose(f);
    return 0;
}

static void cgroup_set_mem(const char* name, size_t limit) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s/memory.max", CGROUP_BASE, name);
    FILE* f = fopen(path, "w");
    if (f) { fprintf(f, "%zu\n", limit); fclose(f); }
}

static void cgroup_remove(const char* name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", CGROUP_BASE, name);
    rmdir(path);
}

static void send_msg(int fd, const char* fmt, ...) {
    char buf[128];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    write(fd, buf, n);
}

static void* recompute_thread(void* arg) {
    (void)arg;
    while (1) {
        sleep(2);
        pthread_mutex_lock(&lock);
        time_t now = time(NULL);
        int total_tasks = 0;
        int count = 0;

        for (int i = 0; i < MAX_CONTAINERS; i++) {
            if (!containers[i].alive) continue;
            if (now - containers[i].last_beat > 10) {
                printf("[sched] container %s timeout\n", containers[i].id);
                char cgname[128];
                snprintf(cgname, sizeof(cgname), "vir-%s", containers[i].id);
                cgroup_remove(cgname);
                close(containers[i].fd);
                containers[i].alive = 0;
                continue;
            }
            total_tasks += containers[i].active_tasks > 0 ? containers[i].active_tasks : 1;
            count++;
        }

        if (count == 0) { pthread_mutex_unlock(&lock); continue; }

        size_t mem_per_task = global_mem / total_tasks;
        if (mem_per_task < 32ULL * 1024 * 1024) mem_per_task = 32ULL * 1024 * 1024;

        for (int i = 0; i < MAX_CONTAINERS; i++) {
            if (!containers[i].alive) continue;
            int tasks = containers[i].active_tasks > 0 ? containers[i].active_tasks : 1;
            size_t new_quota = tasks * mem_per_task;
            if (new_quota > global_mem / 2) new_quota = global_mem / 2;
            if (new_quota != containers[i].quota) {
                containers[i].quota = new_quota;
                char cgname[128];
                snprintf(cgname, sizeof(cgname), "vir-%s", containers[i].id);
                cgroup_set_mem(cgname, new_quota);
                printf("[sched] container %s quota -> %zu MB\n", containers[i].id, new_quota >> 20);
            }
        }
        pthread_mutex_unlock(&lock);
    }
    return NULL;
}

static int set_nonblock(int fd) {
    int fl = fcntl(fd, F_GETFL, 0);
    return fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

int main(int argc, char** argv) {
    global_mem = (argc > 1) ? strtoull(argv[1], NULL, 10) : (2ULL << 30);
    printf("[sched] Pool: %zu MB\n", global_mem >> 20);

    if (access(CGROUP_BASE "/cgroup.controllers", F_OK) < 0) {
        fprintf(stderr, "Error: cgroup v2 not mounted at %s\n", CGROUP_BASE);
        return 1;
    }

    FILE* f = fopen(CGROUP_BASE "/cgroup.subtree_control", "w");
    if (f) { fprintf(f, "+memory\n"); fclose(f); }

    unlink(SOCK_PATH);
    int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (lfd < 0) { perror("socket"); return 1; }

    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    strncpy(addr.sun_path, SOCK_PATH, sizeof(addr.sun_path) - 1);
    if (bind(lfd, (struct sockaddr*)&addr, sizeof(addr)) < 0) { perror("bind"); return 1; }
    listen(lfd, 32);

    int epfd = epoll_create1(0);
    struct epoll_event ev = { .events = EPOLLIN, .data.fd = lfd };
    epoll_ctl(epfd, EPOLL_CTL_ADD, lfd, &ev);

    pthread_t tid;
    pthread_create(&tid, NULL, recompute_thread, NULL);

    printf("[sched] Ready on %s\n", SOCK_PATH);
    struct epoll_event events[MAX_EVENTS];

    while (1) {
        int nfds = epoll_wait(epfd, events, MAX_EVENTS, -1);
        for (int i = 0; i < nfds; i++) {
            int fd = events[i].data.fd;
            if (fd == lfd) {
                int conn = accept(lfd, NULL, NULL);
                if (conn < 0) continue;
                set_nonblock(conn);
                int slot = find_slot();
                if (slot < 0) { close(conn); continue; }

                pthread_mutex_lock(&lock);
                memset(&containers[slot], 0, sizeof(containers[slot]));
                containers[slot].fd = conn;
                containers[slot].alive = 1;
                containers[slot].quota = global_mem / 4;
                containers[slot].last_beat = time(NULL);
                pthread_mutex_unlock(&lock);

                ev.events = EPOLLIN;
                ev.data.fd = conn;
                epoll_ctl(epfd, EPOLL_CTL_ADD, conn, &ev);
            } else {
                char buf[256];
                int n = read(fd, buf, sizeof(buf) - 1);
                pthread_mutex_lock(&lock);
                int slot = find_by_fd(fd);

                if (n <= 0) {
                    if (slot >= 0) {
                        printf("[sched] container %s disconnected\n", containers[slot].id);
                        char cgname[128];
                        snprintf(cgname, sizeof(cgname), "vir-%s", containers[slot].id);
                        cgroup_remove(cgname);
                        containers[slot].alive = 0;
                    }
                    close(fd);
                    epoll_ctl(epfd, EPOLL_CTL_DEL, fd, NULL);
                    pthread_mutex_unlock(&lock);
                    continue;
                }

                buf[n] = '\0';
                if (slot >= 0) {
                    containers[slot].last_beat = time(NULL);
                    if (strncmp(buf, "CREG", 4) == 0) {
                        char id[64];
                        if (sscanf(buf, "CREG %63s", id) == 1) {
                            strncpy(containers[slot].id, id, sizeof(containers[slot].id) - 1);
                            printf("[sched] container registered: %s\n", id);
                        }
                    } else if (strncmp(buf, "CBEAT", 5) == 0) {
                        char id[64];
                        int tasks;
                        if (sscanf(buf, "CBEAT %63s %d", id, &tasks) == 2) {
                            int idx = find_by_id(id);
                            if (idx >= 0) containers[idx].active_tasks = tasks;
                        }
                    } else if (strncmp(buf, "SPAWN", 5) == 0) {
                        char id[64];
                        pid_t pid;
                        if (sscanf(buf, "SPAWN %63s %d", id, &pid) == 2) {
                            strncpy(containers[slot].id, id, sizeof(containers[slot].id) - 1);
                            containers[slot].init_pid = pid;
                            char cgname[128];
                            snprintf(cgname, sizeof(cgname), "vir-%s", id);
                            if (cgroup_create(cgname, pid) == 0) {
                                cgroup_set_mem(cgname, containers[slot].quota);
                                printf("[sched] spawned %s pid=%d\n", id, pid);
                            }
                        }
                    }
                }
                pthread_mutex_unlock(&lock);
            }
        }
    }
    return 0;
}
