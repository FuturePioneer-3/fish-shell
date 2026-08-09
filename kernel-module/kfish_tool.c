/*
 * kfish - 用户态工具
 * 与kfish内核模块配合，提供内核级能力
 * 用法:
 *   kfish status                 查看模块状态
 *   kfish kill <pid> [--brutal]  暴力kill（回收页表）
 *   kfish lookup <pid> <va>      页表查找
 *   kfish walk <pid> <depth> <va> 遍历页表
 *   kfish take                   夺取pid 0
 *   kfish asm <pid> <hexcode>    汇编注入
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <signal.h>
#include <sys/ioctl.h>
#include <sys/types.h>
#include <stdint.h>

#include "kfish.h"

static int dev_fd = -1;

static void usage(const char *prog)
{
    fprintf(stderr,
        "kfish v%s - 内核级shell支持\n"
        "用法:\n"
        "  %s status                    查看模块状态\n"
        "  %s kill <pid> [--brutal]     暴力kill（回收四级页表）\n"
        "  %s lookup <pid> <va>         页表查找 (va为16进制)\n"
        "  %s walk <pid> <depth> <va>   遍历页表 (depth=0:PUD 1:PMD 2:PTE)\n"
        "  %s take                      夺取pid 0控制权\n"
        "  %s asm <pid> <hexcode>       汇编注入\n"
        "  %s version                   显示版本\n",
        KFISH_VERSION, prog, prog, prog, prog, prog, prog, prog);
}

static int open_dev(void)
{
    if (dev_fd >= 0)
        return 0;
    dev_fd = open(KFISH_DEV_PATH, O_RDWR);
    return dev_fd >= 0 ? 0 : -1;
}

static int cmd_version(void)
{
    char ver[32] = {0};
    if (open_dev() < 0) {
        fprintf(stderr, "kfish: 无法打开 %s: %s (模块未加载?)\n",
                KFISH_DEV_PATH, strerror(errno));
        return 1;
    }
    if (ioctl(dev_fd, KFISH_CMD_GET_VERSION, ver) < 0) {
        fprintf(stderr, "kfish: ioctl失败: %s\n", strerror(errno));
        return 1;
    }
    printf("kfish kernel module v%s\n", ver);
    return 0;
}

static int cmd_status(void)
{
    char line[256];
    FILE *f = fopen("/proc/kfish/status", "r");
    if (!f) {
        fprintf(stderr, "kfish: 无法读取 /proc/kfish/status: %s\n", strerror(errno));
        return 1;
    }
    while (fgets(line, sizeof(line), f))
        fputs(line, stdout);
    fclose(f);
    return 0;
}

static int cmd_kill(int argc, char **argv)
{
    struct kfish_kill_req req;
    int brutal = 0;
    unsigned long pid;

    if (argc < 2) {
        fprintf(stderr, "kfish kill: 需要pid参数\n");
        return 1;
    }
    pid = strtoul(argv[1], NULL, 10);
    if (argc >= 3 && strcmp(argv[2], "--brutal") == 0)
        brutal = 1;

    if (open_dev() < 0) {
        fprintf(stderr, "kfish: 无法打开 %s: %s (模块未加载?)\n",
                KFISH_DEV_PATH, strerror(errno));
        return 1;
    }

    memset(&req, 0, sizeof(req));
    req.pid = pid;
    req.mode = brutal ? KFISH_KILL_BRUTAL : KFISH_KILL_SIGNAL;
    req.sig = SIGKILL;
    req.reclaim_pt = brutal;

    if (ioctl(dev_fd, KFISH_CMD_KILL, &req) < 0) {
        fprintf(stderr, "kfish kill %lu: 失败: %s\n", pid, strerror(errno));
        return 1;
    }

    if (brutal)
        printf("kfish: 进程 %lu 已暴力回收 %llu 个页面，页表已清空\n",
               pid, (unsigned long long)req.freed_pages);
    else
        printf("kfish: 信号 SIGKILL 已发送到进程 %lu\n", pid);
    return 0;
}

static int cmd_lookup(int argc, char **argv)
{
    struct kfish_pt_req req;

    if (argc < 3) {
        fprintf(stderr, "kfish lookup: 需要 pid 和 va 参数\n");
        return 1;
    }
    if (open_dev() < 0) {
        fprintf(stderr, "kfish: 无法打开 %s: %s\n", KFISH_DEV_PATH, strerror(errno));
        return 1;
    }

    memset(&req, 0, sizeof(req));
    req.pid = strtoul(argv[1], NULL, 10);
    req.va = strtoull(argv[2], NULL, 16);

    if (ioctl(dev_fd, KFISH_CMD_PT_LOOKUP, &req) < 0) {
        fprintf(stderr, "kfish lookup: va=0x%llx pid=%u: %s\n",
                (unsigned long long)req.va, req.pid, strerror(errno));
        return 1;
    }

    printf("页表解析结果 (pid=%u, va=0x%llx):\n", req.pid,
           (unsigned long long)req.va);
    printf("  物理地址: 0x%llx\n", (unsigned long long)req.pa);
    printf("  命中层级: L%d (%s)\n", req.level,
           req.level == 1 ? "PUD" : req.level == 2 ? "PMD" : "PTE");
    printf("  PTE flags: 0x%x\n", req.flags);
    return 0;
}

static int cmd_walk(int argc, char **argv)
{
    struct kfish_pt_walk_req req;
    int i;

    if (argc < 4) {
        fprintf(stderr, "kfish walk: 需要 pid depth va 参数\n");
        return 1;
    }
    if (open_dev() < 0) {
        fprintf(stderr, "kfish: 无法打开 %s: %s\n", KFISH_DEV_PATH, strerror(errno));
        return 1;
    }

    memset(&req, 0, sizeof(req));
    req.pid = strtoul(argv[1], NULL, 10);
    req.depth = strtoul(argv[2], NULL, 10);
    req.va = strtoull(argv[3], NULL, 16);

    if (ioctl(dev_fd, KFISH_CMD_PT_WALK, &req) < 0) {
        fprintf(stderr, "kfish walk: %s\n", strerror(errno));
        return 1;
    }

    printf("页表遍历 (pid=%u depth=L%d va=0x%llx): %u/%u 个entry存在\n",
           req.pid, req.depth, (unsigned long long)req.va,
           req.present, req.nr_entries);
    for (i = 0; i < (int)req.nr_entries && i < 32; i++) {
        if (req.entries[i])
            printf("  [%3d] 0x%016llx\n", i,
                   (unsigned long long)req.entries[i]);
    }
    return 0;
}

static int cmd_take(int argc, char **argv)
{
    struct kfish_take_req req;

    if (open_dev() < 0) {
        fprintf(stderr, "kfish: 无法打开 %s: %s\n", KFISH_DEV_PATH, strerror(errno));
        return 1;
    }

    memset(&req, 0, sizeof(req));
    req.target_pid = 0;
    req.hook_syscalls = 0;

    if (ioctl(dev_fd, KFISH_CMD_TAKE_PID0, &req) < 0) {
        fprintf(stderr, "kfish take: %s\n", strerror(errno));
        return 1;
    }

    if (req.acquired)
        printf("kfish: 已夺取控制权！当前pid=%llu, 挂载到init(%llu)下\n",
               (unsigned long long)req.current_pid,
               (unsigned long long)req.init_pid);
    else
        printf("kfish take: 夺取失败\n");
    return 0;
}

static int cmd_asm(int argc, char **argv)
{
    struct kfish_asm_req req;
    size_t hexlen, i;
    unsigned int byte;

    if (argc < 3) {
        fprintf(stderr, "kfish asm: 需要 pid 和 hexcode 参数\n");
        return 1;
    }
    if (open_dev() < 0) {
        fprintf(stderr, "kfish: 无法打开 %s: %s\n", KFISH_DEV_PATH, strerror(errno));
        return 1;
    }

    memset(&req, 0, sizeof(req));
    req.pid = strtoul(argv[1], NULL, 10);
    hexlen = strlen(argv[2]);

    /* 解析hex字符串为字节 */
    if (hexlen > sizeof(req.code) * 2) {
        fprintf(stderr, "kfish asm: 代码太长 (最大%zu字节)\n", sizeof(req.code));
        return 1;
    }
    for (i = 0; i < hexlen; i += 2) {
        sscanf(argv[2] + i, "%2x", &byte);
        req.code[i / 2] = (char)byte;
    }
    req.code_len = hexlen / 2;

    if (ioctl(dev_fd, KFISH_CMD_EXEC_ASM, &req) < 0) {
        fprintf(stderr, "kfish asm: %s\n", strerror(errno));
        return 1;
    }

    printf("kfish asm: %zu 字节代码注入 pid=%u @ 0x%llx\n",
           (size_t)req.code_len, req.pid,
           (unsigned long long)req.asm_addr);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        usage(argv[0]);
        return 1;
    }

    if (strcmp(argv[1], "version") == 0)
        return cmd_version();
    if (strcmp(argv[1], "status") == 0)
        return cmd_status();
    if (strcmp(argv[1], "kill") == 0)
        return cmd_kill(argc - 1, argv + 1);
    if (strcmp(argv[1], "lookup") == 0)
        return cmd_lookup(argc - 1, argv + 1);
    if (strcmp(argv[1], "walk") == 0)
        return cmd_walk(argc - 1, argv + 1);
    if (strcmp(argv[1], "take") == 0)
        return cmd_take(argc - 1, argv + 1);
    if (strcmp(argv[1], "asm") == 0)
        return cmd_asm(argc - 1, argv + 1);

    usage(argv[0]);
    return 1;
}
