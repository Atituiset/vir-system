#define _GNU_SOURCE
#include <sched.h>
#include <unistd.h>
#include <sys/mount.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>

#define STACK_SIZE (1024 * 1024)

static char child_stack[STACK_SIZE];

static int pivot_root(const char *new_root, const char *put_old) {
    return syscall(SYS_pivot_root, new_root, put_old);
}

struct child_args {
    char* overlay_mount;
    char* id;
};

static int child_fn(void* arg) {
    struct child_args* args = arg;

    mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL);

    char proc[512];
    snprintf(proc, sizeof(proc), "%s/proc", args->overlay_mount);
    mkdir(proc, 0555);
    mount("proc", proc, "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);

    char tmp[512];
    snprintf(tmp, sizeof(tmp), "%s/tmp", args->overlay_mount);
    mkdir(tmp, 0777);
    mount("tmpfs", tmp, "tmpfs", 0, NULL);

    char sock_src[] = "/tmp/quota-sched.sock";
    char sock_dst[512];
    snprintf(sock_dst, sizeof(sock_dst), "%s/tmp/quota-sched.sock", args->overlay_mount);
    mount(sock_src, sock_dst, NULL, MS_BIND, NULL);

    if (chdir(args->overlay_mount) < 0) {
        perror("chdir");
        return 1;
    }

    mkdir("oldroot", 0755);
    if (pivot_root(".", "oldroot") < 0) {
        perror("pivot_root");
        return 1;
    }

    umount2("/oldroot", MNT_DETACH);
    rmdir("/oldroot");
    chdir("/");

    setenv("CONTAINER_ID", args->id, 1);
    setenv("QUOTA_SOCK", "/tmp/quota-sched.sock", 1);

    pid_t agent_pid = fork();
    if (agent_pid == 0) {
        setsid();
        execl("/agent", "agent", NULL);
        _exit(0);
    }

    execl("/bin/sh", "sh", NULL);
    perror("execl sh");
    return 1;
}

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <overlay-dir> <container-id>\n", argv[0]);
        return 1;
    }

    struct child_args args;
    args.overlay_mount = argv[1];
    args.id = argv[2];

    pid_t pid = clone(child_fn, child_stack + STACK_SIZE,
                      CLONE_NEWNS | CLONE_NEWPID | CLONE_NEWUTS | CLONE_NEWIPC | SIGCHLD,
                      &args);

    if (pid < 0) {
        perror("clone");
        return 1;
    }

    char pidfile[128];
    snprintf(pidfile, sizeof(pidfile), "/tmp/vir-%s.pid", args.id);
    FILE* f = fopen(pidfile, "w");
    if (f) {
        fprintf(f, "%d\n", pid);
        fclose(f);
    }

    printf("PID %d ID %s\n", pid, args.id);
    fflush(stdout);

    waitpid(pid, NULL, 0);
    umount2(args.overlay_mount, MNT_DETACH);
    unlink(pidfile);
    return 0;
}
