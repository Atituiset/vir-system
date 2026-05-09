# 多进程虚拟系统 — 动态内存分配与容器隔离

本项目提供四套互补方案，覆盖从**无特权突破限制**到**完整容器隔离**的全场景需求。

---

## 项目结构

```
.
├── diagnose            # 限制来源诊断工具
├── ns-shell            # 无 root namespace 突破工具
├── nga-launcher        # NGA / opencode 多开启动器（namespace 隔离）
├── nga-box.sh          # NGA 多开降级脚本（纯目录隔离）
├── nga-multi.sh        # NGA 一键多开脚本（整合 launcher + 代理分配）
├── proxy-pool          # SOCKS5 代理池（多上游代理分配）
├── libquota.so         # LD_PRELOAD 内存配额拦截库
├── scheduler           # 用户态内存调度中心
├── scheduler-v2        # 容器版调度中心（cgroup）
├── container-run       # 容器运行时（unshare + pivot_root）
├── agent               # 容器内代理（静态链接）
├── test_alloc          # 内存分配测试程序
├── runner.sh           # libquota 启动包装脚本
├── run-container.sh    # 容器一键启动脚本
├── setup-rootfs.sh     # busybox rootfs 准备脚本
├── Makefile
└── README.md
```

---

## 快速编译

```bash
make all
```

需要 `gcc` 和 `make`。容器方案额外需要 `busybox`（`setup-rootfs.sh` 会提示安装方式）。

---

# 方案一：在线 IDE 突破任务限制（无 root）

**适用场景**：你被分配到一个受限的在线 IDE / Shell 环境，系统只允许同时存在 3 个进程，但你需要运行更多任务。

## 原理

Linux 的 `RLIMIT_NPROC`（`ulimit -u`）是按 **UID** 计数的。通过创建 **User Namespace**，当前 UID 在新的 namespace 内部被映射为 `root(0)`，内核认为这是另一个用户，进程计数器因此重置。

同时叠加 **PID Namespace** 获得独立的进程视图，**Mount Namespace** 重新挂载 `/proc` 让 `ps` 等工具正常工作。

## 使用步骤

### 1. 诊断限制来源

```bash
./diagnose
```

输出示例：

```
=== Limit Diagnosis ===

[1] Resource Limits (ulimit):
  RLIMIT_NPROC (processes)     soft=   3  hard=3

[3] cgroup Limits:
  cgroup v2 detected
  cgroup pids.max:              3  <-- VERY LOW (3 task limit likely here)

[4] Namespace Support:
  Unprivileged user namespace:  YES (breakthrough possible)
```

**关键判断**：
- 如果 `RLIMIT_NPROC` 很低 且 `user namespace: YES` -> `ns-shell` 可以突破
- 如果限制来自 `cgroup pids.max` -> **namespace 无法突破**，因为进程仍在宿主机 cgroup 中

### 2. 创建隔离 namespace

```bash
./ns-shell
```

成功后会进入一个新的 shell：

```
[ns-shell] Maps configured. Waiting for namespace (host PID 12345)...

[ns] Entered namespace. Inside: UID=0 PID=1
```

### 3. 在 namespace 内验证

```bash
ps aux
nproc
ulimit -u
sleep 100 &
sleep 100 &
sleep 100 &
ps aux    # 可以看到多个进程正常运行
```

### 4. 退出

在 namespace 内输入 `exit` 或按 `Ctrl+D`，namespace 自动销毁。

---

# 方案二：完整容器隔离 + 动态内存调度（需 root）

**适用场景**：你拥有一台 Linux 服务器（或 VM），需要为多个用户提供独立的容器环境，并按任务数量动态分配内存。

## 原理

1. **容器隔离**：通过 `clone(CLONE_NEWNS | CLONE_NEWPID | CLONE_NEWUTS | CLONE_NEWIPC)` 创建新容器，使用 **overlayfs** 提供可写层，`pivot_root` 切换根文件系统。
2. **内存硬限制**：通过 **cgroup v2** 的 `memory.max` 控制每个容器的物理内存上限。
3. **动态调度**：调度中心根据每个容器上报的 `active_tasks` 数量，按比例重新计算并调整各容器的 `memory.max`。

## 使用步骤

### 1. 准备 rootfs（只需执行一次）

```bash
# SUSE
zypper install busybox-static

# 创建最小 rootfs
./setup-rootfs.sh
```

### 2. 启动调度中心

```bash
./scheduler-v2 1073741824
```

### 3. 启动容器

```bash
./run-container.sh alice ./rootfs
./run-container.sh bob   ./rootfs
```

### 4. 进入容器

```bash
nsenter -t $(cat /tmp/vir-alice.pid) -m -p /bin/sh
```

---

# 方案三：纯用户态内存配额（无需 root，无需容器）

**适用场景**：你无法获得 root 权限，也无法创建 namespace，但需要在多个进程间动态分配内存。

## 使用步骤

```bash
./scheduler
./runner.sh ./test_alloc 200 1
```

---

# 方案四：NGA / opencode 多开（突破 3 实例限制）

**适用场景**：你在 GitHub Codespace / 云 IDE 环境中运行某个安装在 `~/` 下的程序（如 NGA 客户端、opencode agent 等），该程序自身限制了只能同时运行 3 个实例。

## 原理

这类 home 目录安装的程序通常通过以下方式检测多开：

1. **锁文件**：`~/.nga/lock`、`/tmp/nga.pid` 等
2. **配置目录冲突**：多个实例读写同一套 `~/.config/nga` 或 `~/.nga` 文件（内含鉴权 ID）
3. **进程名扫描**：`ps aux | grep nga` 检查是否已有实例运行
4. **网络指纹**：向服务器上报 IP / 设备标识（**本地隔离无法绕过，需要代理**）

`nga-launcher` 启动前自动**复制** `~/.nga`、`~/.config/nga` 等目录到实例专属路径，通过 **Mount Namespace** 隔离文件系统，叠加 **PID Namespace** 隔离进程视图。如果 namespace 不可用，自动降级为**纯目录隔离**（`nga-box.sh`）。

## 快速开始：一键多开

```bash
make nga-launcher

# 启动 5 个实例（纯本地隔离，单机无代理）
./nga-multi.sh ~/bin/nga-client 5
```

这是最简单的方式。`nga-multi.sh` 会自动调用 `nga-launcher` 为每个实例创建隔离环境。

## 手动控制：单个实例启动

```bash
# 实例 1
./nga-launcher nga1 ~/bin/nga-client

# 实例 2（另开终端）
./nga-launcher nga2 ~/bin/nga-client

# 实例 3...
./nga-launcher nga3 ~/bin/nga-client
```

每个实例会自动：
- 复制 `~/.nga/`、`~/.config/nga/` 等目录到 `/tmp/nga-instances/nga1/.nga/`
- 在 Mount Namespace 内绑定挂载，让程序看到隔离后的副本
- 在 PID Namespace 内运行，让 `ps` 只能看到当前实例

### 降级：纯目录隔离（namespace 被禁用时）

```bash
./nga-box.sh nga1 ~/bin/nga-client
./nga-box.sh nga2 ~/bin/nga-client
```

## 网络指纹隔离（需要代理服务器）

如果你确认限制来自**服务器端网络检测**（同一 IP 只能有 3 个连接），单机无法突破，必须借助代理。

### 1. 准备代理配置文件

创建 `proxies.txt`，每行一个 SOCKS5 代理（无认证）：

```
1.2.3.4:1080
proxy-b.example.com:8080
5.6.7.8:1080
```

### 2. 一键启动（自动分配代理）

```bash
make proxy-pool
./nga-multi.sh ~/bin/nga-client 5 proxies.txt
```

`nga-multi.sh` 会自动：
- 启动 `proxy-pool`，本地监听 1081、1082、1083...
- 每个 NGA 实例分配一个不同的本地代理端口
- 设置 `HTTP_PROXY` / `ALL_PROXY` 环境变量

### 3. proxy-pool 手动启动

```bash
./proxy-pool proxies.txt
```

然后手动让每个实例走不同代理：

```bash
HTTP_PROXY=socks5://127.0.0.1:1081 ./nga-launcher nga1 ~/bin/nga-client
HTTP_PROXY=socks5://127.0.0.1:1082 ./nga-launcher nga2 ~/bin/nga-client
```

**注意**：如果 NGA 程序不读取 `HTTP_PROXY` 环境变量，需要用 `proxychains-ng` 强制代理。

---

# 核心实现要点

## 1. namespace 突破（方案一）

```c
clone(child_fn, stack, CLONE_NEWUSER | CLONE_NEWPID | CLONE_NEWNS | SIGCHLD, arg);
write_map(pid, "uid_map", 0, getuid());  // 当前用户 -> namespace 内 root
write_map(pid, "gid_map", 0, getgid());
```

## 2. 容器运行时（方案二）

```c
mount("overlay", merged, "overlay", 0,
      "lowerdir=rootfs,upperdir=upper,workdir=work");
pivot_root(".", "oldroot");
umount2("/oldroot", MNT_DETACH);
```

## 3. cgroup v2 内存控制（方案二）

```bash
mkdir /sys/fs/cgroup/vir-alice
echo 12345 > /sys/fs/cgroup/vir-alice/cgroup.procs
echo 536870912 > /sys/fs/cgroup/vir-alice/memory.max
```

## 4. LD_PRELOAD 拦截（方案三）

```c
void* malloc(size_t size) {
    if (!check_quota(size)) {
        errno = ENOMEM;
        return NULL;
    }
    return real_malloc(size);
}
```

## 5. NGA 多开隔离（方案四）

`nga-launcher` 在创建 namespace 前自动复制配置文件：

```c
for each dir in [".nga", ".config/nga", ".local/share/nga", ...]:
    cp -rL "$HOME/$dir" "$INSTANCE_DIR/"
```

然后在 Mount Namespace 内绑定挂载，让程序看到隔离后的副本。

---

# 局限性与排错

## 方案一（ns-shell）

| 问题 | 原因 | 解决 |
|------|------|------|
| `clone` 失败 `EPERM` | SUSE 禁用了 unprivileged user namespace | `sysctl kernel.unprivileged_userns_clone=1`（需 root） |
| 突破后仍然只能起 3 个进程 | 限制来自 cgroup `pids.max`，不是 `ulimit` | **无法突破**，需联系管理员 |

## 方案二（容器）

| 问题 | 原因 | 解决 |
|------|------|------|
| `pivot_root` 失败 | overlayfs 直接作为 mount root | 先将 overlayfs 挂载到临时目录 |
| cgroup 写失败 | 宿主机使用 cgroup v1，或没有 `memory` controller | 确认 `/sys/fs/cgroup/cgroup.controllers` 存在且包含 `memory` |

## 方案三（libquota）

| 问题 | 原因 | 解决 |
|------|------|------|
| 某些程序绕过配额 | 直接调用 `brk()` 或 `mmap(MAP_ANONYMOUS)` | `libquota.so` 已拦截 `mmap` 和 `mremap`，`brk` 在 MVP 中直接放行 |

## 方案四（NGA 多开）

| 问题 | 原因 | 解决 |
|------|------|------|
| `nga-launcher` 报 `EPERM` | Codespace 禁用了 namespace | 改用 `./nga-box.sh` 降级方案 |
| 突破后仍被限制 | 服务器端网络指纹检测 | 需要外部代理服务器 + `proxy-pool` |

---

# 安全声明

- 方案一（`ns-shell`）仅用于突破**自己账户**的 `ulimit` 限制，不应用于提权或绕过系统安全策略。
- 方案二（容器）需要 root 权限运行，容器内的 `root` 是映射后的假 root，但仍可能通过内核漏洞逃逸，请勿用于不可信用户。
- 方案三（`LD_PRELOAD`）可以被 `LD_PRELOAD=` 环境变量绕过，仅作为协作式配额，不适合防恶意用户。
