# kfish — 内核级 Shell

基于 [fish-shell](https://github.com/fish-shell/fish-shell)（Rust 版 master）改造的**内核级 Shell**，通过自研内核模块 `kfish.ko` 在用户态提供暴力 `kill`、`vimacpi`、`asm`、`reinit`、`peek` 五个内核命令，并能在启动时自动申请 root 加载模块。

> ⚠️ 本项目为实验/教学性质，`kill --brutal`、`asm`、`reinit -k` 等操作**绕过内核安全机制**，可能造成数据丢失、系统崩溃甚至物理机损坏。**请勿在非测试环境使用。**

---

## 目录

- [功能总览](#功能总览)
- [与上游 fish 的修改点](#与上游-fish-的修改点)
- [权限逻辑](#权限逻辑)
- [内核模块架构](#内核模块架构)
- [构建与打包](#构建与打包)
- [安装](#安装)
- [命令用法](#命令用法)
- [常见问题](#常见问题)
- [安全警告](#安全警告)

---

## 功能总览

| 命令 | 功能 | 危险等级 |
|------|------|----------|
| `kill PID` | 暴力回收目标进程的页表（四级页表逐级下钻），进程静默段错误死亡 | 🔴 高 |
| `kill -s SIG PID` | 普通信号模式（如 `kill -s KILL`、`kill -s 9`） | 🟡 中 |
| `vimacpi PORT VALUE` | 直接写 ACPI 端口（如 `vimacpi 0x80 0x2`） | 🔴 高 |
| `vimacpi reset` | 通过 0xCF9 强制 ACPI 复位，直接重启机器 | 🔴 极高 |
| `asm HEXBYTES...` | 把裸 x86_64 机器码植入内核线程并执行（`asm c3` 为无害 ret） | 🔴 极高 |
| `reinit` | 干净重启用户态：pid1 重新 exec init，内核不 panic、CPU 不复位 | 🔴 极高 |
| `peek PID ADDR [LEN]` | 跨进程读取任意进程虚拟内存并 hexdump | 🔴 高 |

全部命令均由 kfish 自带的内建命令（builtin）实现，不再依赖外部 `kfish_tool`。

---

## 与上游 fish 的修改点

### 1. 改名 fish → kfish

| 文件 | 修改 |
|------|------|
| `Cargo.toml` | `[[bin]] name = "fish"` → `"kfish"`；`default-run = "fish"` → `"kfish"` |
| `src/bin/fish.rs` | `PROGRAM_NAME.set(L!("fish"))` → `L!("kfish")`；`-v` 版本串参数由 `PACKAGE_NAME` 改为 `"kfish"` |

编译产物从 `target/release/fish` 变为 `target/release/kfish`，同时保留了 `fish_key_reader` / `fish_indent` 的按 argv[0] 分发逻辑。

### 2. 新增内核 builtin（`src/builtins/kfish.rs`，全新文件）

五个命令共用一组 `#[repr(C)]` 结构体和 `/dev/kfish` ioctl 客户端：

```rust
// ioctl 命令字，与内核模块 kfish.c 严格一致
const KF_IO_KILL:   u32 = 0x40084b01; // _IOW('K',1,struct kf_kill_req{pid,level})
const KF_IO_ASM:    u32 = 0x40104b02; // _IOW('K',2,struct kf_asm_req{size,code})
const KF_IO_REINIT: u32 = 0x40044b03; // _IOW('K',3,struct kf_reinit_req{mode})
const KF_IO_PEEK:   u32 = 0xc0204b04; // _IOWR('K',4,struct kf_peek_req)
const KF_IO_ACPI:   u32 = 0x40084b05; // _IOW('K',5,struct kf_acpi_req{port,value})
```

- **`kill`**：默认暴力回收页表，`-b [LEVEL]` / `--level N` 指定层级（0=清 PTE、1=清零 PTE 页、2=丢弃 PMD、3=丢弃 PUD/P4D），`-s/--signal` 退回普通 `libc::kill`，`-l` 列出信号。
- **`vimacpi`**：`PORT VALUE` 两个参数写端口；`reset` 走 0xCF9 强制复位。
- **`asm`**：`-f FILE` 从文件读、或直接给十六进制字节；上限 4096 字节。
- **`reinit`**：干净重启用户态——kprobe 拆 init 的 SIGKILL 过滤 + 拦截 "Attempted to kill init" panic，pid1 重新 `kernel_execve("/sbin/init")`，内核不 panic、CPU 不复位。
- **`peek`**：默认读 64 字节，可指定 LEN（1–4096），输出带 ASCII 的 hexdump。

参数解析遵循 fish 的 `WGetopter` 约定（`-h/--help` 自动路由），错误统一走 `eprintf!` + `STATUS_CMD_ERROR`。

### 3. builtin 注册表（`src/builtins/mod.rs` + `src/builtins/shared/misc.rs`）

- `mod.rs`：`pub mod kfish;`（插在 `jobs` 与 `math` 之间，保持字母序）。
- `misc.rs` 的 `BUILTIN_DATAS`：按 ASCII 顺序插入 5 项——
  `asm`（argparse 与 bg 之间）、`kill`（jobs 与 math 之间）、`peek`（path 与 printf 之间）、`reinit`（realpath 与 return 之间）、`vimacpi`（ulimit 与 wait 之间）。
- `builtin_get_desc()` 同步添加 5 条中文语义描述。
- 该表有 `assert_sorted_by_name!` 编译期断言，顺序必须严格正确。

### 4. 启动自动加载模块（`src/bin/fish.rs` 新增 `ensure_kfish_module()`）

```rust
fn ensure_kfish_module() {
    // 1. /dev/kfish 已存在 → 直接用
    // 2. 找不到 kfish.ko → 打印提示，回退普通 fish
    // 3. euid==0 → 直接 insmod
    // 4. 非 root → sudo -n insmod
    // 失败一律静默回退，绝不阻塞 shell 启动
}
```

在 `throwing_main()` 的 `threads::init()` 之后立即调用。模块路径查找顺序：
`/usr/local/lib/kfish.ko` → `/usr/lib/kfish.ko` → `/lib/modules/kfish.ko` → `/home/fish-shell-master/kfish-kmod/kfish.ko`。

### 5. kill 包装函数（`share/functions/kill.fish`）

上游 fish 用 `function kill` 包装外部 `command kill`（用于扩展 `%job` 语法），会遮蔽我们的 builtin。改为：

```fish
if builtin --names | grep -qx kill
    function kill
        set -l args (__fish_expand_pid_args $argv)
        builtin kill $args
    end
else if command -q kill
    ...  # 上游原始逻辑
end
```

优先走 kfish 的暴力 kill builtin，仍保留 `%job` 展开能力。

### 6. 内核模块从多文件重构为单文件

上游版（`kfish_main.c` / `kfish_pagetable.c` / `kfish_kill.c` / `kfish_proc.c` / `kfish_tool.c`）已废弃，全部重写为单个 `kernel-module/kfish.c`（约 10.6 KB），适配 **7.1.6-arch1-1** 内核的新 API：

| 旧 API | 新实现 |
|--------|--------|
| `vm_area_struct->vm_next` | `find_vma(mm, addr)` 循环 |
| `pte_offset_map_lock`（未导出） | `pmd_page_vaddr(pmd)` + `pte_lockptr(mm, pmd)` + `ptep_get`/`ptep_get_and_clear` |
| `*_large` 宏 | `*_leaf` 宏 |
| `pte_free`/`pud_free`（依赖未导出的 `pagetable_free_kernel`） | 只清 PTE 页 / `pmd_clear` / `pud_clear` / `p4d_clear` |
| `flush_tlb_range`（x86 被 `#ifndef MODULE` 排除） | zap 后 `send_sig(SIGSEGV)` 让进程静默崩溃 |
| `execmem_alloc`/`set_memory_rw`/`init_mm`（未导出） | `vmalloc` + 手动清 `_PAGE_NX` + `kthread_run` + `vfree` |

主设备号动态分配（当前为 234:0），`class_create`（单参数）+ `device_create` 自动建 `/dev/kfish` 节点。

---

## 权限逻辑

遵循「先检查模块 → 无则看 root → root 则加载 → 非 root 则申请 → 申请不到退回正常 fish」：

```
启动 kfish
  │
  ├─ /dev/kfish 存在？ ──是──► 直接进入内核模式（五个命令可用）
  │
  ├─ 否：找到 kfish.ko？
  │     └─ 没找到 ──► 打印提示，以普通 fish 运行
  │
  ├─ euid == 0（root）？ ──是──► insmod kfish.ko ──► 进入内核模式
  │
  └─ 非 root：sudo -n insmod kfish.ko
        ├─ 成功 ──► 进入内核模式
        └─ 失败（无 sudo 权限/无密码）──► 静默回退普通 fish
```

> 使用 `sudo -n` 是为了**非交互**申请，避免启动时卡住等待密码。普通用户若在 `/etc/sudoers` 配置了 NOPASSWD 的 insmod 权限，kfish 会自动提权加载。

---

## 内核模块架构

```
┌─────────────────────────┐         ioctl          ┌──────────────────────────┐
│        kfish shell       │ ─────────────────────► │        kfish.ko          │
│  (Rust fish 改造版)       │  /dev/kfish            │  ├─ kill: 四级页表回收    │
│  src/builtins/kfish.rs   │                        │  ├─ asm: vmalloc+清NX     │
│  5 个 builtin + ioctl 客户端│                        │  ├─ acpi: outb 写端口     │
└─────────────────────────┘                        │  ├─ reinit: 给 init 发信号 │
                                                   │  └─ peek: follow_page 读    │
                                                   │     用户内存（root 直通）    │
                                                   └──────────────────────────┘
```

模块维护者友好结构：
- `kfish_main` / `kfish_kill` / `kfish_asm` / `kfish_acpi` / `kfish_reinit` / `kfish_peek` 等 `static const struct file_operations` 分发函数。
- 所有越权检查在 `kfish_ioctl` 入口统一做（仅 `CAP_SYS_ADMIN`）。

---

## 构建与打包

### 构建源码

```bash
# 1. 内核模块
cd kernel-module
make                          # 需要 linux-headers（arch: sudo pacman -S linux-headers）
# 产物: kernel-module/kfish.ko

# 2. kfish shell
cd ../fish-shell
cargo build --release --bin kfish
# 产物: fish-shell/target/release/kfish
```

### 生成 pkg.tar.zst（Arch 包）

```bash
# 方式 A：脚本一键打包（生成 tar.zst / zst / pkg.tar.zst 三种）
bash install/package.sh

# 方式 B：makepkg 直接构建
cd pkg
# 把 kfish.ko / target/release/kfish / kfish.service 拷到 pkg/src/ 后：
makepkg -f
```

产物（`dist/` 或 `pkg/`）：

```
kfish-0.1.0-2-x86_64.pkg.tar.zst   # Arch 可安装包（推荐）
kfish-0.1.0.tar.zst                # 普通 tar.zst
kfish-0.1.0.zst                    # 纯 zstd 压缩
```

---

## 安装

```bash
# 方式 A：pacman 安装 pkg.tar.zst
sudo pacman -U dist/kfish-0.1.0-2-x86_64.pkg.tar.zst

# 方式 B：脚本安装
sudo bash install/install.sh

# 加载模块（两种任选）
sudo systemctl start kfish
# 或
sudo insmod /lib/modules/$(uname -r)/kfish/kfish.ko
```

安装后 `/dev/kfish` 权限为 `crw-------`（root:root），普通用户需 sudo 运行 kfish 才能用内核命令。若想放开，可 `sudo chmod 666 /dev/kfish`（有风险）。

---

## 命令用法

### kill — 暴力回收页表

```bash
kfish kill 1234              # 默认 level 1：清零 PTE 页，进程静默段错误
kfish kill -b 1234           # 同上（--brutal 简写）
kfish kill -b 3 1234         # level 3：连 PUD/P4D 一起丢
kfish kill --level 2 1234    # 指定层级
kfish kill -s TERM 1234      # 退回普通信号
kfish kill -s 9 1234         # SIGKILL
kfish kill -l                # 列出支持信号
kfish kill %job              # 配合 fish 的 %job 语法
```

### vimacpi — 写 ACPI 端口

```bash
kfish vimacpi 0x80 0x2       # 写 0x02 到调试端口 0x80
kfish vimacpi 0x64 0xFE      # 经典键盘控制器复位（部分主板）
kfish vimacpi reset          # 0xCF9 强制 ACPI 复位 = 立即重启
```

### asm — 内核植入并执行机器码

```bash
kfish asm c3                 # 0xC3 = ret，无害，用于测试通道
kfish asm "31 c0 c3"         # xor eax,eax; ret
kfish asm -f shellcode.bin   # 从二进制文件读取
kfish asm -q 90 90 c3        # quiet 模式（不打印确认）
```

> 任何错误字节都可能 panic 内核！先备份，建议虚拟机测试。

### reinit — 干净重启用户态

```bash
kfish reinit              # pid1 重新 exec /sbin/init，用户态干净重启
```

原理（参考 test_mod）：内核会过滤发给 init 的 SIGKILL，且 init 死亡会触发 panic。kfish 用 kretprobe 钩 `prepare_signal` 放行 SIGKILL，再用 kprobe 拦截 "Attempted to kill init!" panic，改为 `emergency_sync()` 刷盘后让 pid1 重新 `kernel_execve("/sbin/init")`——内核态不重启、CPU 不复位，用户态服务全部重新拉起。

### peek — 跨进程读内存

```bash
kfish peek 1234 0x400000          # 读 64 字节
kfish peek 1234 0x7ffd0000 256    # 读 256 字节
# 输出示例：
# peek: pid 1234 @ 0x400000 (64 bytes)
# 00400000  7f 45 4c 46 02 01 01 00 ...
```

---

## 常见问题

**Q：非 root 启动时提示 "kfish: could not load kernel module"？**
A：正常。`sudo -n` 无法非交互提权时按设计回退普通 fish。给用户配 NOPASSWD 或改用 root 登录即可。

**Q：`/dev/kfish` 不存在？**
A：模块未加载。`sudo systemctl start kfish` 或手动 insmod。

**Q：运行五个命令报 "kfish kernel module unavailable"？**
A：检查模块是否加载（`lsmod | grep kfish`）、/dev/kfish 是否存在、当前是否 root。

**Q：内核日志出现 `Bad rss-counter state`？**
A：暴力 kill 回收页表后内核计数未完全同步，属于已知的破坏性副作用，不影响系统稳定性，但说明该操作确实绕过正常路径。

**Q：升级内核后 kfish.ko 无法加载？**
A：内核模块必须匹配当前内核版本，重新 `cd kernel-module && make` 编译。

---

## 安全警告

1. **`kill` 暴力模式**：绕过常规信号/退出路径直接回收页表，进程无法清理，可能留下脏状态、数据丢失。
2. **`asm`**：任意内核代码执行，写错一行直接 panic，**等于主机崩溃**。
3. **`reinit` / `vimacpi reset`**：不可逆，立即让机器重启/宕机。
4. **`peek`**：可读任意进程内存（含其他用户/root 进程），属敏感越权能力。
5. 本项目仅供学习内核原理使用；对任何后果概不负责。

---

## 测试记录（本仓库已验证）

| 测试项 | 结果 |
|--------|------|
| `asm c3` 内核植入 | ✅ 成功 |
| `vimacpi 0x80 0x2` 写端口 | ✅ 成功 |
| `peek` 跨进程读 ELF 头 | ✅ 成功 |
| `kill` 暴力回收（sleep 进程） | ✅ 目标进程静默 SIGSEGV 死亡（exit=139） |
| 非 root 降级回退 | ✅ 正常 |
| root 启动自动加载模块 | ✅ `kfish: kernel module loaded, kernel powers active` |

---

*项目地址：https://github.com/FuturePioneer-3/fish-shell*
