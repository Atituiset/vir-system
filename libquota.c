#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <dlfcn.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <pthread.h>
#include <stdatomic.h>
#include <errno.h>
#include <stdint.h>
#include <malloc.h>
#include <stdarg.h>

/* ---------- real functions ---------- */
static void* (*real_malloc)(size_t) = NULL;
static void* (*real_calloc)(size_t, size_t) = NULL;
static void* (*real_realloc)(void*, size_t) = NULL;
static void  (*real_free)(void*) = NULL;
static void* (*real_mmap)(void*, size_t, int, int, int, off_t) = NULL;
static int   (*real_munmap)(void*, size_t) = NULL;
static void* (*real_mremap)(void*, size_t, size_t, int, ...) = NULL;

/* ---------- state ---------- */
static atomic_size_t quota_bytes = 0;
static atomic_int    under_pressure = 0;
static atomic_int    init_done = 0;
static int           ctl_fd = -1;
static pid_t         my_pid = 0;

/* ---------- init-phase bump allocator ---------- */
static char   init_buf[8192];
static size_t init_off = 0;

static void* init_alloc(size_t sz) {
    sz = (sz + 7) & ~7;
    if (init_off + sz > sizeof(init_buf)) {
        return mmap(NULL, sz, PROT_READ | PROT_WRITE,
                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    }
    void* p = init_buf + init_off;
    init_off += sz;
    return p;
}

static void* wrap_dlsym(const char* name) {
    void* p = dlsym(RTLD_NEXT, name);
    if (!p) {
        const char* msg = "[quota] dlsym failed\n";
        write(2, msg, strlen(msg));
        _exit(1);
    }
    return p;
}

/* ---------- read RSS without stdio (no malloc recursion) ---------- */
static size_t get_vmrss(void) {
    int fd = open("/proc/self/status", O_RDONLY);
    if (fd < 0) return 0;
    char buf[4096];
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return 0;
    buf[n] = '\0';

    char* p = strstr(buf, "VmRSS:");
    if (!p) return 0;
    p += 6;
    while (*p == ' ' || *p == '\t') p++;
    size_t kb = 0;
    while (*p >= '0' && *p <= '9') {
        kb = kb * 10 + (*p - '0');
        p++;
    }
    return kb * 1024;
}

/* ---------- quota check ---------- */
static int check_quota(size_t add) {
    size_t q = atomic_load(&quota_bytes);
    if (q == 0) return 1;

    size_t rss = get_vmrss();
    if (rss + add > q) {
        malloc_trim(0);
        rss = get_vmrss();
        if (rss + add > q) {
            atomic_store(&under_pressure, 1);
            return 0;
        }
    }
    atomic_store(&under_pressure, 0);
    return 1;
}

/* ---------- scheduler communication ---------- */
static int connect_sched(const char* path) {
    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return -1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);

    if (connect(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }
    char buf[64];
    int n = snprintf(buf, sizeof(buf), "REG %d\n", my_pid);
    write(fd, buf, n);
    return fd;
}

static void handle_response(const char* data, size_t len) {
    char buf[256];
    if (len >= sizeof(buf)) len = sizeof(buf) - 1;
    memcpy(buf, data, len);
    buf[len] = '\0';

    char* line = strtok(buf, "\n");
    while (line) {
        size_t v;
        if (sscanf(line, "QUOTA %zu", &v) == 1) {
            atomic_store(&quota_bytes, v);
        } else if (sscanf(line, "SHRINK %zu", &v) == 1) {
            malloc_trim(0);
            if (get_vmrss() > v)
                atomic_store(&under_pressure, 1);
        }
        line = strtok(NULL, "\n");
    }
}

static void* hb_thread(void* arg) {
    (void)arg;
    while (1) {
        sleep(1);
        if (ctl_fd < 0) continue;

        size_t rss = get_vmrss();
        int pressure = atomic_load(&under_pressure);

        char buf[128];
        int n = snprintf(buf, sizeof(buf), "BEAT %zu %d\n", rss, pressure);
        write(ctl_fd, buf, n);

        char resp[256];
        n = recv(ctl_fd, resp, sizeof(resp) - 1, MSG_DONTWAIT);
        if (n > 0) handle_response(resp, (size_t)n);
    }
    return NULL;
}

/* ---------- hooks ---------- */
void* malloc(size_t size) {
    if (!atomic_load(&init_done)) return init_alloc(size);
    if (!check_quota(size)) { errno = ENOMEM; return NULL; }
    return real_malloc(size);
}

void free(void* ptr) {
    if (!atomic_load(&init_done)) return;
    if (ptr >= (void*)init_buf && ptr < (void*)(init_buf + sizeof(init_buf))) return;
    real_free(ptr);
}

void* calloc(size_t n, size_t sz) {
    size_t total = n * sz;
    if (!atomic_load(&init_done)) {
        void* p = init_alloc(total);
        memset(p, 0, total);
        return p;
    }
    if (!check_quota(total)) { errno = ENOMEM; return NULL; }
    return real_calloc(n, sz);
}

void* realloc(void* ptr, size_t size) {
    if (!atomic_load(&init_done)) {
        void* p = init_alloc(size);
        if (ptr) memcpy(p, ptr, size);
        return p;
    }
    if (!check_quota(size)) { errno = ENOMEM; return NULL; }
    return real_realloc(ptr, size);
}

void* mmap(void* addr, size_t len, int prot, int flags, int fd, off_t off) {
    if (!atomic_load(&init_done))
        return real_mmap(addr, len, prot, flags, fd, off);

    int is_anon = (flags & MAP_ANONYMOUS) || fd == -1;
    if (!is_anon) return real_mmap(addr, len, prot, flags, fd, off);

    if (!check_quota(len)) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    return real_mmap(addr, len, prot, flags, fd, off);
}

int munmap(void* addr, size_t len) {
    if (!atomic_load(&init_done)) return real_munmap(addr, len);
    return real_munmap(addr, len);
}

void* mremap(void* old, size_t old_sz, size_t new_sz, int flags, ...) {
    if (!atomic_load(&init_done)) {
        va_list ap;
        va_start(ap, flags);
        void* p = real_mremap(old, old_sz, new_sz, flags, va_arg(ap, void*));
        va_end(ap);
        return p;
    }
    if (new_sz > old_sz && !check_quota(new_sz - old_sz)) {
        errno = ENOMEM;
        return MAP_FAILED;
    }
    va_list ap;
    va_start(ap, flags);
    void* p = real_mremap(old, old_sz, new_sz, flags, va_arg(ap, void*));
    va_end(ap);
    return p;
}

/* ---------- public API for reporting tasks ---------- */
void quota_set_tasks(int n) {
    if (ctl_fd < 0) return;
    char buf[64];
    int len = snprintf(buf, sizeof(buf), "TASKS %d\n", n);
    write(ctl_fd, buf, len);
}

/* ---------- constructor ---------- */
__attribute__((constructor))
void quota_init(void) {
    if (atomic_load(&init_done)) return;

    my_pid = getpid();
    const char* q = getenv("QUOTA_BYTES");
    if (q) atomic_store(&quota_bytes, strtoull(q, NULL, 10));

    const char* s = getenv("QUOTA_SOCK");
    if (s) ctl_fd = connect_sched(s);

    real_malloc  = wrap_dlsym("malloc");
    real_calloc  = wrap_dlsym("calloc");
    real_realloc = wrap_dlsym("realloc");
    real_free    = wrap_dlsym("free");
    real_mmap    = wrap_dlsym("mmap");
    real_munmap  = wrap_dlsym("munmap");
    real_mremap  = wrap_dlsym("mremap");

    atomic_store(&init_done, 1);

    pthread_t t;
    pthread_create(&t, NULL, hb_thread, NULL);
    pthread_detach(t);
}
