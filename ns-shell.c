#define _GNU_SOURCE
#include <sched.h>
#include <unistd.h>
#include <sys/wait.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>

#define STACK_SIZE (1024 * 1024)

static char child_stack[STACK_SIZE];

struct child_args {
    int pipe_fd[2];
};

static int child_fn(void* arg) {
    struct child_args* args = arg;
    close(args->pipe_fd[1]);

    char buf;
    read(args->pipe_fd[0], &buf, 1);
    close(args->pipe_fd[0]);

    sethostname("breakout", 8);

    mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL);
    mount("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
    mount("tmpfs", "/tmp", "tmpfs", 0, NULL);

    printf("[ns] Entered namespace. Inside: UID=%d PID=%d\n", getuid(), getpid());

    if (mkdir("/sys/fs/cgroup/breakout", 0755) == 0) {
        int fd = open("/sys/fs/cgroup/cgroup.subtree_control", O_WRONLY);
        if (fd >= 0) {
            write(fd, "+memory +pids\n", 14);
            close(fd);
        }
        fd = open("/sys/fs/cgroup/breakout/cgroup.procs", O_WRONLY);
        if (fd >= 0) {
            char pid_str[32];
            snprintf(pid_str, sizeof(pid_str), "%d\n", getpid());
            write(fd, pid_str, strlen(pid_str));
            close(fd);
            printf("[ns] Inner cgroup created at /sys/fs/cgroup/breakout\n");
        }
    }

    char* shell = getenv("SHELL");
    if (!shell) shell = "/bin/bash";
    execlp(shell, shell, NULL);
    execlp("/bin/sh", "sh", NULL);
    perror("exec shell");
    return 1;
}

static void write_map(pid_t pid, const char* file, int inner, int outer) {
    char path[256];
    snprintf(path, sizeof(path), "/proc/%d/%s", pid, file);
    int fd = open(path, O_WRONLY);
    if (fd < 0) { perror(path); return; }
    char buf[256];
    snprintf(buf, sizeof(buf), "%d %d 1\n", inner, outer);
    write(fd, buf, strlen(buf));
    close(fd);
}

int main(int argc, char** argv) {
    (void)argc; (void)argv;
    printf("[ns-shell] Attempting namespace breakout...\n");

    struct child_args args;
    if (pipe(args.pipe_fd) < 0) { perror("pipe"); return 1; }

    int flags = CLONE_NEWUSER | CLONE_NEWPID | CLONE_NEWNS | CLONE_NEWUTS | CLONE_NEWIPC;
    pid_t pid = clone(child_fn, child_stack + STACK_SIZE, flags | SIGCHLD, &args);

    if (pid < 0) {
        perror("clone");
        fprintf(stderr, "[ns-shell] Failed. Possible causes:\n");
        fprintf(stderr, "  1. kernel.unprivileged_userns_clone = 0 (SUSE may disable this)\n");
        fprintf(stderr, "  2. Seccomp blocking clone with NEWUSER\n");
        fprintf(stderr, "  3. Already at process limit (cgroup pids.max)\n");
        return 1;
    }

    close(args.pipe_fd[0]);

    char path[256];
    snprintf(path, sizeof(path), "/proc/%d/setgroups", pid);
    int fd = open(path, O_WRONLY);
    if (fd >= 0) { write(fd, "deny", 4); close(fd); }

    write_map(pid, "uid_map", 0, getuid());
    write_map(pid, "gid_map", 0, getgid());

    write(args.pipe_fd[1], "x", 1);
    close(args.pipe_fd[1]);

    printf("[ns-shell] Maps configured. Waiting for namespace (host PID %d)...\n\n", pid);

    waitpid(pid, NULL, 0);
    printf("\n[ns-shell] Namespace exited.\n");
    return 0;
}
