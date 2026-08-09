# kfish - 内核级Shell

基于 [fish-shell](https://github.com/fish-shell/fish-shell) 改造的内核级shell，提供四级页表操作能力。

## 功能

- **`kfish kill PID --brutal`** - 暴力kill：直接回收目标进程的四级页表虚拟内存，释放所有物理页后终结进程
- **`kfish lookup PID VA`** - 页表查找：解析虚拟地址对应的物理地址
- **`kfish walk PID DEPTH VA`** - 页表遍历：查看各层级页表条目
- **`kfish take`** - 夺取pid 0控制权，权限提升
- **`kfish asm PID HEXCODE`** - 汇编注入
- **`kfish load` / `kfish status`** - 模块加载/状态查看

## 目录结构

```
kfish/
├── fish-shell/          # 改造后的fish shell（Rust）
│   └── src/builtins/kfish.rs   # kfish builtin命令实现
├── kernel-module/       # kfish内核模块（C）
│   ├── kfish_main.c     # 模块主入口 + ioctl分发
│   ├── kfish_pagetable.c # 四级页表操作 + 暴力kill
│   ├── kfish_kill.c     # pid 0夺取 + 汇编注入
│   ├── kfish_proc.c     # /proc/kfish接口
│   ├── kfish.h          # 共享头文件
│   └── kfish_tool.c     # 用户态测试工具
└── install/             # 安装脚本 + systemd服务
```

## 构建

```bash
# 内核模块
cd kernel-module && make

# fish shell（含kfish builtin）
cd fish-shell && cargo build --release --bin fish
```

## 安装

```bash
sudo bash install/install.sh
```

## 使用

```bash
# 加载模块
sudo systemctl start kfish
# 或 sudo insmod /lib/modules/$(uname -r)/kfish/kfish.ko

# 查看状态
kfish status

# 暴力kill
kfish kill 12345 --brutal
```

## 架构

```
┌─────────────────┐         ioctl          ┌──────────────────┐
│   kfish shell   │ ──────────────────────► │   kfish.ko       │
│  (fish改造版)    │  /dev/kfish            │  四级页表操作     │
│  Rust builtin   │                        │  暴力kill/夺pid0  │
└─────────────────┘                        └──────────────────┘
```

## 安全警告

- `kill --brutal` 绕过内核常规退出路径，直接回收页表，可能导致数据丢失
- `take` 修改进程树和权限，慎用
- 需要root权限和已加载的内核模块
