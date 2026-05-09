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

struct args {
    int pipe_fd[2];
    char* instance_dir;
    char* program;
    char** argv;
    char* home;
    int has_pid_ns;
};

static int child_fn(void* v) {
    struct args* a = v;
    close(a->pipe_fd[1]);
    char buf; read(a->pipe_fd[0], &buf, 1); close(a->pipe_fd[0]);

    mount(NULL, "/", NULL, MS_REC | MS_PRIVATE, NULL);

    /* 隔离 /tmp */
    char tmp[512]; snprintf(tmp, sizeof(tmp), "%s/tmp", a->instance_dir);
    mkdir(tmp, 0777);
    mount("tmpfs", tmp, "tmpfs", 0, NULL);

    /* 隔离用户配置目录 */
    const char* cfg_dirs[] = {
        ".config", ".local", ".cache", ".nga",
        ".config/nga", ".local/share/nga", ".local/share/opencode",
        ".cache/nga", ".cache/opencode", NULL
    };
    for (int i = 0; cfg_dirs[i]; i++) {
        char real_p[512], fake_p[512];
        snprintf(real_p, sizeof(real_p), "%s/%s", a->instance_dir, cfg_dirs[i]);
        snprintf(fake_p, sizeof(fake_p), "%s/%s", a->home, cfg_dirs[i]);
        mkdir(real_p, 0755); mkdir(fake_p, 0755);
        mount(real_p, fake_p, NULL, MS_BIND, NULL);
    }

    /* 重新挂载 /proc */
    mount("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);

    /* 修正 XDG 路径 */
    char xdg_cfg[512], xdg_cache[512], xdg_data[512];
    snprintf(xdg_cfg, sizeof(xdg_cfg), "%s/.config", a->instance_dir);
    snprintf(xdg_cache, sizeof(xdg_cache), "%s/.cache", a->instance_dir);
    snprintf(xdg_data, sizeof(xdg_data), "%s/.local/share", a->instance_dir);

    setenv("HOME", a->home, 1);
    setenv("NGA_INSTANCE_DIR", a->instance_dir, 1);
    setenv("XDG_CONFIG_HOME", xdg_cfg, 1);
    setenv("XDG_CACHE_HOME", xdg_cache, 1);
    setenv("XDG_DATA_HOME", xdg_data, 1);

    printf("[instance] Started. PID=%d HOME=%s\n", getpid(), a->home);

    execvp(a->program, a->argv);
    perror("execvp");
    return 1;
}

static void write_map(pid_t pid, const char* f, int in_id, int out_id) {
    char p[256]; snprintf(p, sizeof(p), "/proc/%d/%s", pid, f);
    int fd = open(p, O_WRONLY);
    if (fd < 0) return;
    char b[64]; snprintf(b, sizeof(b), "%d %d 1\n", in_id, out_id);
    write(fd, b, strlen(b)); close(fd);
}

static void run_no_namespace(struct args* a) {
    printf("[launcher] Namespace unavailable, using directory isolation only.\n");

    char xdg_cfg[512], xdg_cache[512], xdg_data[512];
    snprintf(xdg_cfg, sizeof(xdg_cfg), "%s/.config", a->instance_dir);
    snprintf(xdg_cache, sizeof(xdg_cache), "%s/.cache", a->instance_dir);
    snprintf(xdg_data, sizeof(xdg_data), "%s/.local/share", a->instance_dir);

    setenv("HOME", a->instance_dir, 1);
    setenv("XDG_CONFIG_HOME", xdg_cfg, 1);
    setenv("XDG_CACHE_HOME", xdg_cache, 1);
    setenv("XDG_DATA_HOME", xdg_data, 1);
    setenv("TMPDIR", a->instance_dir, 1);

    pid_t pid = fork();
    if (pid == 0) {
        chdir(a->instance_dir);
        execvp(a->program, a->argv);
        perror("execvp");
        _exit(1);
    }
    waitpid(pid, NULL, 0);
}

/* 复制配置文件到实例目录 */
static void copy_configs(const char* home, const char* idir) {
    char cmd[8192];

    snprintf(cmd, sizeof(cmd),
             "mkdir -p '%s/.config' '%s/.local/share' '%s/.cache' '%s/.nga'",
             idir, idir, idir, idir);
    (void)system(cmd);

    const char* dirs[] = {
        ".nga", ".config/nga", ".config/opencode",
        ".local/share/nga", ".local/share/opencode",
        ".cache/nga", ".cache/opencode", NULL
    };

    for (int i = 0; dirs[i]; i++) {
        char src[512];
        snprintf(src, sizeof(src), "%s/%s", home, dirs[i]);
        if (access(src, F_OK) == 0) {
            snprintf(cmd, sizeof(cmd), "cp -rL '%s' '%s/' 2>/dev/null", src, idir);
            (void)system(cmd);
        }
    }
}

int main(int argc, char** argv) {
    if (argc < 3) {
        fprintf(stderr, "Usage: %s <instance-name> <program> [args...]\n", argv[0]);
        fprintf(stderr, "Example: %s nga1 ~/bin/nga-client\n", argv[0]);
        fprintf(stderr, "         %s nga2 ~/bin/nga-client --task=second\n", argv[0]);
        return 1;
    }

    char* name = argv[1];
    char* prog = argv[2];
    char** pargv = &argv[2];

    char* home = getenv("HOME");
    if (!home) home = "/tmp";

    char idir[512];
    snprintf(idir, sizeof(idir), "/tmp/nga-instances/%s", name);
    mkdir("/tmp/nga-instances", 0755);
    mkdir(idir, 0755);

    /* 复制配置文件 */
    copy_configs(home, idir);

    struct args a = {
        .instance_dir = idir,
        .program = prog,
        .argv = pargv,
        .home = home,
        .has_pid_ns = 0
    };

    pipe(a.pipe_fd);

    int flags = CLONE_NEWUSER | CLONE_NEWNS | CLONE_NEWIPC;
    pid_t pid = clone(child_fn, child_stack + STACK_SIZE, flags | CLONE_NEWPID | SIGCHLD, &a);

    if (pid < 0) {
        pid = clone(child_fn, child_stack + STACK_SIZE, flags | SIGCHLD, &a);
        if (pid < 0) {
            run_no_namespace(&a);
            return 0;
        }
    } else {
        a.has_pid_ns = 1;
    }

    close(a.pipe_fd[0]);

    char p[256]; snprintf(p, sizeof(p), "/proc/%d/setgroups", pid);
    int fd = open(p, O_WRONLY);
    if (fd >= 0) { write(fd, "deny", 4); close(fd); }

    write_map(pid, "uid_map", 0, getuid());
    write_map(pid, "gid_map", 0, getgid());

    write(a.pipe_fd[1], "x", 1);
    close(a.pipe_fd[1]);

    printf("[launcher] Instance '%s' started (host PID %d, pid_ns=%s)\n",
           name, pid, a.has_pid_ns ? "yes" : "no");
    printf("[launcher] Config copied to: %s/.nga\n", idir);
    printf("[launcher] Waiting for instance to exit...\n");

    waitpid(pid, NULL, 0);
    printf("[launcher] Instance '%s' exited.\n", name);
    return 0;
}
