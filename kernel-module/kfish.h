#ifndef _KFISH_H_
#define _KFISH_H_

#ifdef __KERNEL__
#include <linux/ioctl.h>
#include <linux/types.h>
#else
#include <sys/ioctl.h>
#include <stdint.h>
#endif

/* 用户态与内核态共享的类型定义 */
#ifndef __KERNEL__
typedef uint8_t __u8;
typedef uint16_t __u16;
typedef uint32_t __u32;
typedef uint64_t __u64;
#endif

#define KFISH_DEV_NAME "kfish"
#define KFISH_DEV_PATH "/dev/kfish"
#define KFISH_PROC_DIR "kfish"
#define KFISH_VERSION "0.1.0"

#define KFISH_IOCTL_MAGIC 'K'

#define KFISH_CMD_GET_VERSION   _IOR(KFISH_IOCTL_MAGIC, 0x01, char[32])
#define KFISH_CMD_KILL          _IOWR(KFISH_IOCTL_MAGIC, 0x02, struct kfish_kill_req)
#define KFISH_CMD_SELF_PID      _IOR(KFISH_IOCTL_MAGIC, 0x03, __u32)
#define KFISH_CMD_PT_LOOKUP     _IOWR(KFISH_IOCTL_MAGIC, 0x04, struct kfish_pt_req)
#define KFISH_CMD_PT_WALK       _IOWR(KFISH_IOCTL_MAGIC, 0x05, struct kfish_pt_walk_req)
#define KFISH_CMD_TAKE_PID0     _IOWR(KFISH_IOCTL_MAGIC, 0x06, struct kfish_take_req)
#define KFISH_CMD_EXEC_ASM      _IOWR(KFISH_IOCTL_MAGIC, 0x07, struct kfish_asm_req)
#define KFISH_CMD_GET_PT_STATS  _IOR(KFISH_IOCTL_MAGIC, 0x08, struct kfish_pt_stats)

/* 暴力kill模式 */
enum kfish_kill_mode {
    KFISH_KILL_SIGNAL = 0,      /* 普通信号kill */
    KFISH_KILL_BRUTAL = 1,      /* 暴力回收四级页表 */
    KFISH_KILL_TOTAL   = 2,     /* 暴力+信号 */
};

struct kfish_kill_req {
    __u32 pid;                   /* 目标进程pid */
    __u32 mode;                  /* kfish_kill_mode */
    __u32 sig;                   /* 信号（mode=KILL_SIGNAL时用） */
    __u32 reclaim_pt;            /* 是否回收页表 */
    __u64 freed_pages;           /* 返回：释放的页数 */
};

/* 页表操作 */
struct kfish_pt_req {
    __u32 pid;                   /* 目标进程pid */
    __u64 va;                    /* 虚拟地址 */
    __u64 pa;                    /* 物理地址（返回） */
    __u32 flags;                 /* PTE flags（返回） */
    __u32 level;                 /* 命中层级（返回） */
};

struct kfish_pt_walk_req {
    __u32 pid;
    __u32 depth;                 /* 0=PUD,1=PMD,2=PTE */
    __u64 va;
    __u64 entries[512];          /* 返回：该层所有entry */
    __u32 nr_entries;
    __u32 present;
};

struct kfish_pt_stats {
    __u64 total_pages;
    __u64 freed_pages;
    __u64 kills;
};

/* 夺取pid 0 */
struct kfish_take_req {
    __u32 target_pid;            /* 要夺取的pid（默认0） */
    __u32 hook_syscalls;         /* 是否劫持syscalls */
    __u64 current_pid;           /* 返回：当前pid */
    __u64 init_pid;              /* 返回：init pid */
    __u32 acquired;              /* 返回：是否成功 */
};

/* 汇编注入 */
struct kfish_asm_req {
    __u32 pid;                   /* 目标进程 */
    __u64 asm_addr;              /* 注入地址 */
    __u64 code_len;              /* 代码长度 */
    char code[256];              /* 机器码 */
    __u32 saved_ctx[16];         /* 保存的寄存器 */
    __u32 restored;
};

#ifdef __KERNEL__
/* 内核态实现函数（kfish_main.c调用） */
long kfish_kill_impl(struct kfish_kill_req *req);
long kfish_pt_lookup_impl(struct kfish_pt_req *req);
long kfish_pt_walk_impl(struct kfish_pt_walk_req *req);
long kfish_take_pid0_impl(struct kfish_take_req *req);
long kfish_exec_asm_impl(struct kfish_asm_req *req);
void kfish_get_pt_stats_impl(struct kfish_pt_stats *stats);
int kfish_proc_init(void);
void kfish_proc_exit(void);
pte_t *kfish_pte_offset_map(pmd_t *pmd, unsigned long addr);
#endif

#endif /* _KFISH_H_ */
