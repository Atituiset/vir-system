#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>

int main() {
    const char* sock = getenv("QUOTA_SOCK");
    const char* cid = getenv("CONTAINER_ID");
    if (!sock) sock = "/tmp/quota-sched.sock";
    if (!cid) cid = "unknown";

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) { perror("socket"); return 1; }

    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    strncpy(addr.sun_path, sock, sizeof(addr.sun_path) - 1);

    if (connect(fd, (struct sockaddr*)&addr, sizeof(addr)) < 0) {
        perror("connect");
        return 1;
    }

    char buf[128];
    int n = snprintf(buf, sizeof(buf), "CREG %s\n", cid);
    write(fd, buf, n);

    int tasks = 1;
    while (1) {
        sleep(2);
        n = snprintf(buf, sizeof(buf), "CBEAT %s %d\n", cid, tasks);
        write(fd, buf, n);
    }
    return 0;
}
