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

#define MAX_EVENTS 64
#define MAX_PROCS  256
#define SOCK_PATH  "/tmp/quota-sched.sock"

struct proc_info {
    int    fd;
    pid_t  pid;
    size_t quota;
    size_t used;
    int    active_tasks;
    int    pressure;
    time_t last_beat;
    int    alive;
};

static struct proc_info procs[MAX_PROCS];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static size_t global_mem = 0;

static int find_slot(void) {
    for (int i = 0; i < MAX_PROCS; i++)
        if (!procs[i].alive) return i;
    return -1;
}

static int find_by_fd(int fd) {
    for (int i = 0; i < MAX_PROCS; i++)
        if (procs[i].alive && procs[i].fd == fd) return i;
    return -1;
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

        for (int i = 0; i < MAX_PROCS; i++) {
            if (!procs[i].alive) continue;
            if (now - procs[i].last_beat > 5) {
                printf("[sched] pid %d timeout, removed\n", procs[i].pid);
                close(procs[i].fd);
                procs[i].alive = 0;
                continue;
            }
            total_tasks += procs[i].active_tasks > 0 ? procs[i].active_tasks : 1;
            count++;
        }

        if (count == 0) {
            pthread_mutex_unlock(&lock);
            continue;
        }

        size_t mem_per_task = global_mem / total_tasks;
        if (mem_per_task < 16ULL * 1024 * 1024) mem_per_task = 16ULL * 1024 * 1024;

        for (int i = 0; i < MAX_PROCS; i++) {
            if (!procs[i].alive) continue;

            int tasks = procs[i].active_tasks > 0 ? procs[i].active_tasks : 1;
            size_t new_quota = tasks * mem_per_task;
            if (new_quota > global_mem / 2) new_quota = global_mem / 2;

            if (new_quota != procs[i].quota) {
                procs[i].quota = new_quota;
                send_msg(procs[i].fd, "QUOTA %zu\n", new_quota);
                if (procs[i].used > new_quota)
                    send_msg(procs[i].fd, "SHRINK %zu\n", new_quota);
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
    global_mem = (argc > 1) ? strtoull(argv[1], NULL, 10)
                            : (2ULL << 30);   /* default 2 GB */
    printf("[sched] Pool: %zu MB\n", global_mem >> 20);

    unlink(SOCK_PATH);

    int lfd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (lfd < 0) { perror("socket"); return 1; }

    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    strncpy(addr.sun_path, SOCK_PATH, sizeof(addr.sun_path) - 1);

    if (bind(lfd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("bind"); return 1;
    }
    listen(lfd, 32);

    int epfd = epoll_create1(0);
    struct epoll_event ev = { .events = EPOLLIN, .data.fd = lfd };
    epoll_ctl(epfd, EPOLL_CTL_ADD, lfd, &ev);

    pthread_t tid;
    pthread_create(&tid, NULL, recompute_thread, NULL);

    printf("[sched] Listening on %s\n", SOCK_PATH);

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
                memset(&procs[slot], 0, sizeof(procs[slot]));
                procs[slot].fd = conn;
                procs[slot].alive = 1;
                procs[slot].quota = global_mem / 4;
                procs[slot].last_beat = time(NULL);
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
                        printf("[sched] pid %d disconnected\n", procs[slot].pid);
                        procs[slot].alive = 0;
                    }
                    close(fd);
                    epoll_ctl(epfd, EPOLL_CTL_DEL, fd, NULL);
                    pthread_mutex_unlock(&lock);
                    continue;
                }

                buf[n] = '\0';
                if (slot >= 0) {
                    procs[slot].last_beat = time(NULL);

                    if (strncmp(buf, "REG", 3) == 0) {
                        sscanf(buf, "REG %d", &procs[slot].pid);
                        send_msg(fd, "QUOTA %zu\n", procs[slot].quota);
                    } else if (strncmp(buf, "BEAT", 4) == 0) {
                        sscanf(buf, "BEAT %zu %d",
                               &procs[slot].used, &procs[slot].pressure);
                    } else if (strncmp(buf, "TASKS", 5) == 0) {
                        sscanf(buf, "TASKS %d", &procs[slot].active_tasks);
                        printf("[sched] pid %d tasks -> %d\n",
                               procs[slot].pid, procs[slot].active_tasks);
                    }
                }
                pthread_mutex_unlock(&lock);
            }
        }
    }
    return 0;
}
