#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* stub: overridden by libquota.so at runtime via LD_PRELOAD */
__attribute__((weak)) void quota_set_tasks(int n) { (void)n; }

int main(int argc, char** argv) {
    int mb     = (argc > 1) ? atoi(argv[1]) : 100;
    int tasks  = (argc > 2) ? atoi(argv[2]) : 1;
    int sleep_s = (argc > 3) ? atoi(argv[3]) : 30;

    printf("[test] pid=%d allocate %d MB tasks=%d sleep=%ds\n",
           getpid(), mb, tasks, sleep_s);

    quota_set_tasks(tasks);

    size_t sz = (size_t)mb * 1024 * 1024;
    char* p = malloc(sz);
    if (!p) {
        perror("malloc failed");
        return 1;
    }

    memset(p, 0xAB, sz);
    printf("[test] memory touched, sleeping\n");

    for (int i = 0; i < sleep_s; i++) {
        sleep(1);
        quota_set_tasks(tasks);
    }

    free(p);
    printf("[test] done\n");
    return 0;
}
