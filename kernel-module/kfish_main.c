/*
 * kfish - 内核级shell支持模块
 * 提供四级页表暴力回收、进程夺取、汇编注入能力
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/fs.h>
#include <linux/miscdevice.h>
#include <linux/ioctl.h>
#include <linux/slab.h>
#include <linux/uaccess.h>
#include <linux/cred.h>
#include <linux/pid.h>
#include <linux/sched.h>
#include <linux/version.h>

#include "kfish.h"

#define DRIVER_NAME "kfish"
#define DRIVER_AUTHOR "kfish project"
#define DRIVER_DESC "kfish kernel support module"

static long kfish_stats = 0;

static long kfish_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
    long ret = 0;
    void __user *user_arg = (void __user *)arg;

    switch (cmd) {
    case KFISH_CMD_GET_VERSION: {
        char version[32] = KFISH_VERSION;
        if (copy_to_user(user_arg, version, sizeof(version)))
            ret = -EFAULT;
        break;
    }
    case KFISH_CMD_SELF_PID: {
        __u32 pid = task_tgid_nr(current);
        if (copy_to_user(user_arg, &pid, sizeof(pid)))
            ret = -EFAULT;
        break;
    }
    case KFISH_CMD_KILL: {
        struct kfish_kill_req req;
        if (copy_from_user(&req, user_arg, sizeof(req))) {
            ret = -EFAULT;
            break;
        }
        ret = kfish_kill_impl(&req);
        if (!ret) {
            if (copy_to_user(user_arg, &req, sizeof(req)))
                ret = -EFAULT;
        }
        break;
    }
    case KFISH_CMD_PT_LOOKUP: {
        struct kfish_pt_req req;
        if (copy_from_user(&req, user_arg, sizeof(req))) {
            ret = -EFAULT;
            break;
        }
        ret = kfish_pt_lookup_impl(&req);
        if (!ret) {
            if (copy_to_user(user_arg, &req, sizeof(req)))
                ret = -EFAULT;
        }
        break;
    }
    case KFISH_CMD_PT_WALK: {
        struct kfish_pt_walk_req req;
        if (copy_from_user(&req, user_arg, sizeof(req))) {
            ret = -EFAULT;
            break;
        }
        ret = kfish_pt_walk_impl(&req);
        if (!ret) {
            if (copy_to_user(user_arg, &req, sizeof(req)))
                ret = -EFAULT;
        }
        break;
    }
    case KFISH_CMD_TAKE_PID0: {
        struct kfish_take_req req;
        if (copy_from_user(&req, user_arg, sizeof(req))) {
            ret = -EFAULT;
            break;
        }
        ret = kfish_take_pid0_impl(&req);
        if (!ret) {
            if (copy_to_user(user_arg, &req, sizeof(req)))
                ret = -EFAULT;
        }
        break;
    }
    case KFISH_CMD_EXEC_ASM: {
        struct kfish_asm_req req;
        if (copy_from_user(&req, user_arg, sizeof(req))) {
            ret = -EFAULT;
            break;
        }
        ret = kfish_exec_asm_impl(&req);
        if (!ret) {
            if (copy_to_user(user_arg, &req, sizeof(req)))
                ret = -EFAULT;
        }
        break;
    }
    case KFISH_CMD_GET_PT_STATS: {
        struct kfish_pt_stats stats;
        kfish_get_pt_stats_impl(&stats);
        if (copy_to_user(user_arg, &stats, sizeof(stats)))
            ret = -EFAULT;
        break;
    }
    default:
        ret = -ENOTTY;
        break;
    }

    return ret;
}

static const struct file_operations kfish_fops = {
    .owner = THIS_MODULE,
    .unlocked_ioctl = kfish_ioctl,
};

static struct miscdevice kfish_miscdev = {
    .minor = MISC_DYNAMIC_MINOR,
    .name = KFISH_DEV_NAME,
    .fops = &kfish_fops,
};

static int __init kfish_init(void)
{
    int ret;

    ret = misc_register(&kfish_miscdev);
    if (ret) {
        pr_err("kfish: failed to register misc device: %d\n", ret);
        return ret;
    }

    ret = kfish_proc_init();
    if (ret) {
        pr_err("kfish: failed to init procfs: %d\n", ret);
        misc_deregister(&kfish_miscdev);
        return ret;
    }

    pr_info("kfish: v%s loaded. 核心模块就绪！\n", KFISH_VERSION);
    return 0;
}

static void __exit kfish_exit(void)
{
    kfish_proc_exit();
    misc_deregister(&kfish_miscdev);
    pr_info("kfish: unloaded.\n");
}

module_init(kfish_init);
module_exit(kfish_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR(DRIVER_AUTHOR);
MODULE_DESCRIPTION(DRIVER_DESC);
MODULE_VERSION(KFISH_VERSION);
