CC      = gcc
CFLAGS  = -O2 -Wall -pthread

all: libquota.so scheduler test_alloc diagnose ns-shell container-run agent scheduler-v2 nga-launcher proxy-pool

libquota.so: libquota.c
	$(CC) -fPIC -shared $(CFLAGS) -o $@ $< -ldl

scheduler: scheduler.c
	$(CC) $(CFLAGS) -o $@ $<

test_alloc: test_alloc.c
	$(CC) $(CFLAGS) -o $@ $<

diagnose: diagnose.c
	$(CC) $(CFLAGS) -o $@ $<

ns-shell: ns-shell.c
	$(CC) $(CFLAGS) -o $@ $<

container-run: container-run.c
	$(CC) $(CFLAGS) -o $@ $<

agent: agent.c
	$(CC) -static -O2 -Wall -o $@ $<

scheduler-v2: scheduler-v2.c
	$(CC) $(CFLAGS) -o $@ $<

nga-launcher: nga-launcher.c
	$(CC) $(CFLAGS) -o $@ $<

proxy-pool: proxy-pool.c
	$(CC) $(CFLAGS) -o $@ $<

clean:
	rm -f libquota.so scheduler test_alloc diagnose ns-shell container-run agent scheduler-v2 nga-launcher proxy-pool

.PHONY: all clean
