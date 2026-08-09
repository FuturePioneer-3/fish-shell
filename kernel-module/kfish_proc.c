/*
 * kfish procfs接口
 * /proc/kfish/status - 模块状态
 * /proc/kfish/help    - 使用说明
 */
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/seq_file.h>
#include <linux/version.h>

#include "kfish.h"

void kfish_proc_exit(void);

extern void kfish_get_pt_stats_impl(struct kfish_pt_stats *stats);

static struct proc_dir_entry *kfish_proc_dir;
static struct proc_dir_entry *kfish_proc_status;
static struct proc_dir_entry *kfish_proc_help;

static int kfish_status_show(struct seq_file *m, void *v)
{
    struct kfish_pt_stats stats;

    kfish_get_pt_stats_impl(&stats);

    seq_printf(m, "kfish v%s\n", KFISH_VERSION);
    seq_printf(m, "status: loaded\n");
    seq_printf(m, "total_pages_reaped: %llu\n", stats.total_pages);
    seq_printf(m, "freed_pages: %llu\n", stats.freed_pages);
    seq_printf(m, "brutal_kills: %llu\n", stats.kills);
    return 0;
}

static int kfish_status_open(struct inode *inode, struct file *file)
{
    return single_open(file, kfish_status_show, NULL);
}

static int kfish_help_show(struct seq_file *m, void *v)
{
    seq_puts(m,
        "kfish - 内核级shell支持模块\n"
        "=============================\n"
        "可用ioctl命令：\n"
        "  KFISH_CMD_GET_VERSION  - 获取模块版本\n"
        "  KFISH_CMD_KILL         - 暴力kill（回收四级页表）\n"
        "  KFISH_CMD_SELF_PID     - 获取自身pid\n"
        "  KFISH_CMD_PT_LOOKUP    - 页表查找（va->pa）\n"
        "  KFISH_CMD_PT_WALK      - 遍历页表\n"
        "  KFISH_CMD_TAKE_PID0    - 夺取pid 0\n"
        "  KFISH_CMD_EXEC_ASM     - 汇编注入\n"
        "  KFISH_CMD_GET_PT_STATS - 页表统计\n"
        "\n用法示例：\n"
        "  kfish kill <pid> --brutal   暴力kill\n"
        "  kfish lookup <pid> <va>     页表查找\n"
        "  kfish walk <pid> <depth> <va> 遍历页表\n"
        "  kfish take --pid0           夺取pid 0\n"
        "  kfish asm <pid> <hex>       汇编注入\n");
    return 0;
}

static int kfish_help_open(struct inode *inode, struct file *file)
{
    return single_open(file, kfish_help_show, NULL);
}

static const struct proc_ops kfish_status_ops = {
    .proc_open = kfish_status_open,
    .proc_read = seq_read,
    .proc_lseek = seq_lseek,
    .proc_release = single_release,
};

static const struct proc_ops kfish_help_ops = {
    .proc_open = kfish_help_open,
    .proc_read = seq_read,
    .proc_lseek = seq_lseek,
    .proc_release = single_release,
};

int kfish_proc_init(void)
{
    kfish_proc_dir = proc_mkdir(KFISH_PROC_DIR, NULL);
    if (!kfish_proc_dir)
        return -ENOMEM;

    kfish_proc_status = proc_create("status", 0444, kfish_proc_dir, &kfish_status_ops);
    if (!kfish_proc_status)
        goto fail;

    kfish_proc_help = proc_create("help", 0444, kfish_proc_dir, &kfish_help_ops);
    if (!kfish_proc_help)
        goto fail;

    return 0;

fail:
    kfish_proc_exit();
    return -ENOMEM;
}

void kfish_proc_exit(void)
{
    if (kfish_proc_help)
        proc_remove(kfish_proc_help);
    if (kfish_proc_status)
        proc_remove(kfish_proc_status);
    if (kfish_proc_dir)
        proc_remove(kfish_proc_dir);
    kfish_proc_help = NULL;
    kfish_proc_status = NULL;
    kfish_proc_dir = NULL;
}
