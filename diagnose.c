#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <sched.h>
#include <errno.h>

static void check_rlimit(int res, const char* name) {
    struct rlimit rl;
    if (getrlimit(res, &rl) == 0) {
        printf("  %-28s soft=%4lu  hard=%lu\n", name,
               (unsigned long)rl.rlim_cur, (unsigned long)rl.rlim_max);
    }
}

static void check_cgroup_pids(void) {
    FILE* f = fopen("/proc/self/cgroup", "r");
    if (!f) { printf("  Cannot read /proc/self/cgroup\n"); return; }

    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char* p = strstr(line, "::");
        if (!p) continue;
        p += 2;
        p[strcspn(p, "\n\r")] = '\0';

        char path[512];
        snprintf(path, sizeof(path), "/sys/fs/cgroup%s/pids.max", p);

        FILE* pf = fopen(path, "r");
        if (pf) {
            char val[64] = {0};
            if (fgets(val, sizeof(val), pf)) {
                val[strcspn(val, "\n\r")] = '\0';
                printf("  cgroup pids.max:            %s", val);
                if (strcmp(val, "max") != 0) {
                    long v = atol(val);
                    if (v > 0 && v <= 10)
                        printf("  <-- VERY LOW (%.0f task limit likely here)", v - 1.0);
                }
                printf("\n");
            }
            fclose(pf);
        }

        // Also check memory.max
        snprintf(path, sizeof(path), "/sys/fs/cgroup%s/memory.max", p);
        pf = fopen(path, "r");
        if (pf) {
            char val[64] = {0};
            if (fgets(val, sizeof(val), pf)) {
                val[strcspn(val, "\n\r")] = '\0';
                printf("  cgroup memory.max:          %s\n", val);
            }
            fclose(pf);
        }
    }
    fclose(f);
}

static int test_user_ns(void) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        if (unshare(CLONE_NEWUSER) == 0) {
            _exit(0);
        } else {
            _exit(1);
        }
    }
    int status;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static int test_pid_ns(void) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        if (unshare(CLONE_NEWPID) == 0) {
            _exit(0);
        } else {
            _exit(1);
        }
    }
    int status;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

int main(void) {
    printf("=== Limit Diagnosis ===\n\n");

    printf("[1] Resource Limits (ulimit):\n");
    check_rlimit(RLIMIT_NPROC,  "RLIMIT_NPROC (processes)");
    check_rlimit(RLIMIT_NOFILE, "RLIMIT_NOFILE (files)");
    check_rlimit(RLIMIT_AS,     "RLIMIT_AS (address space)");
    check_rlimit(RLIMIT_STACK,  "RLIMIT_STACK");
    check_rlimit(RLIMIT_CPU,    "RLIMIT_CPU");

    printf("\n[2] Current User / UID:\n");
    printf("  UID=%d  EUID=%d  GID=%d\n", (int)getuid(), (int)geteuid(), (int)getgid());

    printf("\n[3] cgroup Limits:\n");
    if (access("/sys/fs/cgroup/cgroup.controllers", F_OK) == 0) {
        printf("  cgroup v2 detected\n");
        check_cgroup_pids();
    } else {
        printf("  cgroup v2 NOT found at /sys/fs/cgroup\n");
    }

    printf("\n[4] Namespace Support:\n");
    int ok = test_user_ns();
    printf("  Unprivileged user namespace:  %s\n", ok ? "YES (breakthrough possible)" : "NO");
    if (!ok) {
        printf("    -> Check: sysctl kernel.unprivileged_userns_clone\n");
    }
    ok = test_pid_ns();
    printf("  Unprivileged PID namespace:   %s\n", ok ? "YES" : "NO");

    printf("\n[5] Analysis:\n");
    struct rlimit rl;
    getrlimit(RLIMIT_NPROC, &rl);
    if (rl.rlim_cur <= 5) {
        printf("  RLIMIT_NPROC is very low. User namespace can bypass this.\n");
    }

    printf("\nRun ./ns-shell to attempt breakout.\n");
    return 0;
}
