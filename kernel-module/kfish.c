// SPDX-License-Identifier: GPL-2.0
// kfish kernel module - brutal page-table kill, asm implant, reinit, peek, acpi port write
// Interfaces with the kfish shell via /dev/kfish ioctls.
#define pr_fmt(fmt) KBUILD_MODNAME ": " fmt

#include <linux/module.h>
#include <linux/fs.h>
#include <linux/cdev.h>
#include <linux/device.h>
#include <linux/uaccess.h>
#include <linux/sched.h>
#include <linux/sched/mm.h>
#include <linux/sched/signal.h>
#include <linux/pid.h>
#include <linux/mm.h>
#include <linux/highmem.h>
#include <linux/execmem.h>
#include <linux/vmalloc.h>
#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <asm/pgtable_types.h>
#include <asm/io.h>
#include <asm/pgalloc.h>

#define KF_DEV_NAME "kfish"
#define KF_CLASS_NAME "kfish"
#define KF_MAX_CODE 4096

#define KF_MAGIC 0x4b

struct kf_kill_req {
	pid_t pid;
	int level;
};
struct kf_asm_req {
	unsigned long size;
	char __user *code;
};
struct kf_reinit_req {
	int mode;
};
struct kf_peek_req {
	pid_t pid;
	unsigned long addr;
	unsigned long size;
	char __user *buf;
};
struct kf_acpi_req {
	unsigned int port;
	unsigned int value;
};

#define KF_IO_KILL   _IOW(KF_MAGIC, 1, struct kf_kill_req)
#define KF_IO_ASM    _IOW(KF_MAGIC, 2, struct kf_asm_req)
#define KF_IO_REINIT _IOW(KF_MAGIC, 3, struct kf_reinit_req)
#define KF_IO_PEEK   _IOWR(KF_MAGIC, 4, struct kf_peek_req)
#define KF_IO_ACPI   _IOW(KF_MAGIC, 5, struct kf_acpi_req)

static dev_t kf_devno;
static struct cdev kf_cdev;
static struct class *kf_class;

/*
 * Brutally reclaim page tables of one VMA.
 * level 0: clear all present PTEs (process will SIGSEGV on next access)
 * level 1: additionally free PTE pages (reclaim level-4 table pages)
 * level 2: additionally free PMD tables (reclaim level-3 pages / 4-level walk)
 * level 3: additionally free PUD tables (reclaim into 5-level walk)
 */
static void kf_zap_vma(struct mm_struct *mm, struct vm_area_struct *vma, int level)
{
	unsigned long addr = vma->vm_start;
	const unsigned long end = vma->vm_end;

	while (addr < end) {
		pgd_t *pgd;
		p4d_t *p4d;
		pud_t *pud;
		pmd_t *pmd;
		pte_t *pte;
		spinlock_t *ptl;
		pmd_t pmd_v;
		unsigned long next;

		pgd = pgd_offset(mm, addr);
		if (pgd_none(*pgd) || pgd_bad(*pgd)) {
			addr = pgd_addr_end(addr, end);
			continue;
		}
		p4d = p4d_offset(pgd, addr);
		if (p4d_none(*p4d) || p4d_bad(*p4d)) {
			addr = p4d_addr_end(addr, end);
			continue;
		}
		if (level >= 3 && !p4d_leaf(*p4d)) {
			/* reclaim 5th-level page table entry: whole 512GB block gone */
			p4d_clear(p4d);
			addr = p4d_addr_end(addr, end);
			continue;
		}
		pud = pud_offset(p4d, addr);
		if (pud_none(*pud) || pud_bad(*pud)) {
			addr = pud_addr_end(addr, end);
			continue;
		}
		if (level >= 2 && !pud_leaf(*pud)) {
			/* reclaim 4th-level page table entry: whole 1GB block gone */
			pud_clear(pud);
			addr = pud_addr_end(addr, end);
			continue;
		}
		if (pud_leaf(*pud)) {
			pud_clear(pud);
			addr = pud_addr_end(addr, end);
			continue;
		}
		pmd = pmd_offset(pud, addr);
		if (pmd_none(*pmd) || pmd_bad(*pmd)) {
			addr = pmd_addr_end(addr, end);
			continue;
		}
		if (pmd_leaf(*pmd)) {
			pmd_clear(pmd);
			addr = pmd_addr_end(addr, end);
			continue;
		}
		next = pmd_addr_end(addr, end);
		pmd_v = READ_ONCE(*pmd);
		if (pmd_none(pmd_v))
			goto next_pmd;
		ptl = pte_lockptr(mm, pmd);
		spin_lock(ptl);
		if (level >= 1) {
			/* reclaim 4th-level page table page: zero the whole PTE page */
			memset((void *)pmd_page_vaddr(pmd_v), 0, PAGE_SIZE);
		} else {
			unsigned long p = addr;
			for (pte = (pte_t *)pmd_page_vaddr(pmd_v); p < next; p += PAGE_SIZE, pte++)
				if (pte_present(ptep_get(pte)))
					ptep_get_and_clear(mm, p, pte);
		}
		spin_unlock(ptl);
next_pmd:
		addr = next;
	}
}

static int kf_ioctl_kill(void __user *arg)
{
	struct kf_kill_req req;
	struct task_struct *task;
	struct mm_struct *mm;
	struct vm_area_struct *vma;
	unsigned long addr;

	if (copy_from_user(&req, arg, sizeof(req)))
		return -EFAULT;

	task = pid_task(find_vpid(req.pid), PIDTYPE_PID);
	if (!task)
		return -ESRCH;
	mm = get_task_mm(task);
	if (!mm)
		return -EINVAL;

	mmap_read_lock(mm);
	addr = 0;
	while ((vma = find_vma(mm, addr)) != NULL) {
		kf_zap_vma(mm, vma, req.level);
		addr = vma->vm_end;
		if (!addr)
			break;
	}
	mmap_read_unlock(mm);
	mmput(mm);

	/* page tables are gone: make the process silently segfault */
	send_sig(SIGSEGV, task, 0);
	return 0;
}

static void kf_make_exec(void *addr, size_t size)
{
	unsigned long a = (unsigned long)addr;
	unsigned long end = a + size;

	while (a < end) {
		pgd_t *pgd = pgd_offset(current->mm, a);
		p4d_t *p4d;
		pud_t *pud;
		pmd_t *pmd;
		pte_t *pte;
		spinlock_t *ptl;
		pmd_t pmd_v;
		pte_t pte_v;

		if (pgd_none(*pgd) || pgd_bad(*pgd))
			return;
		p4d = p4d_offset(pgd, a);
		if (p4d_none(*p4d) || p4d_bad(*p4d))
			return;
		pud = pud_offset(p4d, a);
		if (pud_none(*pud) || pud_bad(*pud) || pud_leaf(*pud))
			return;
		pmd = pmd_offset(pud, a);
		if (pmd_none(*pmd) || pmd_bad(*pmd) || pmd_leaf(*pmd))
			return;
		pmd_v = READ_ONCE(*pmd);
		if (pmd_none(pmd_v))
			return;
		ptl = pte_lockptr(current->mm, pmd);
		spin_lock(ptl);
		pte = (pte_t *)pmd_page_vaddr(pmd_v) + ((a >> PAGE_SHIFT) & (PTRS_PER_PTE - 1));
		pte_v = ptep_get(pte);
		if (!pte_none(pte_v) && (pte_val(pte_v) & _PAGE_NX)) {
			pte_v = __pte(pte_val(pte_v) & ~_PAGE_NX);
			set_pte_at(current->mm, a, pte, pte_v);
		}
		spin_unlock(ptl);
		a += PAGE_SIZE;
	}
}

static int kf_asm_thread(void *arg)
{
	void (*fn)(void) = (void (*)(void))arg;
	fn();
	msleep(100);
	vfree(arg);
	return 0;
}

static int kf_ioctl_asm(void __user *arg)
{
	struct kf_asm_req req;
	void *code;

	if (copy_from_user(&req, arg, sizeof(req)))
		return -EFAULT;
	if (req.size == 0 || req.size > KF_MAX_CODE)
		return -EINVAL;

	code = vmalloc(req.size);
	if (!code)
		return -ENOMEM;
	kf_make_exec(code, req.size);
	if (copy_from_user(code, req.code, req.size)) {
		vfree(code);
		return -EFAULT;
	}
	if (IS_ERR(kthread_run(kf_asm_thread, code, "kfish-asm"))) {
		vfree(code);
		return -ENOMEM;
	}
	return 0;
}

static int kf_ioctl_reinit(void __user *arg)
{
	struct kf_reinit_req req;
	struct task_struct *init;

	if (copy_from_user(&req, arg, sizeof(req)))
		return -EFAULT;

	init = pid_task(find_vpid(1), PIDTYPE_PID);
	if (!init)
		return -ESRCH;

	pr_info("reinit: restarting init (pid 1), mode %d\n", req.mode);
	if (req.mode == 1)
		send_sig(SIGKILL, init, 0);
	else
		send_sig(SIGTERM, init, 0);
	return 0;
}

static int kf_ioctl_peek(void __user *arg)
{
	struct kf_peek_req req;
	struct task_struct *task;
	struct mm_struct *mm;
	unsigned long addr, remaining;
	unsigned long copied = 0;
	char *out;

	if (copy_from_user(&req, arg, sizeof(req)))
		return -EFAULT;
	if (req.size == 0 || req.size > KF_MAX_CODE)
		return -EINVAL;

	task = pid_task(find_vpid(req.pid), PIDTYPE_PID);
	if (!task)
		return -ESRCH;
	mm = get_task_mm(task);
	if (!mm)
		return -EINVAL;

	out = kmalloc(req.size, GFP_KERNEL);
	if (!out) {
		mmput(mm);
		return -ENOMEM;
	}

	addr = req.addr;
	remaining = req.size;
	mmap_read_lock(mm);
	while (remaining) {
		unsigned long page_off = addr & ~PAGE_MASK;
		unsigned long n = min(remaining, PAGE_SIZE - page_off);
		pgd_t *pgd = pgd_offset(mm, addr);
		p4d_t *p4d;
		pud_t *pud;
		pmd_t *pmd;
		pmd_t pmd_v;
		pte_t *pte;
		spinlock_t *ptl;
		struct page *page;
		pte_t pte_v;
		void *src;
		int filled = 0;

		if (pgd_none(*pgd) || pgd_bad(*pgd))
			goto next;
		p4d = p4d_offset(pgd, addr);
		if (p4d_none(*p4d) || p4d_bad(*p4d))
			goto next;
		pud = pud_offset(p4d, addr);
		if (pud_none(*pud) || pud_bad(*pud) || pud_leaf(*pud))
			goto next;
		pmd = pmd_offset(pud, addr);
		if (pmd_none(*pmd) || pmd_bad(*pmd) || pmd_leaf(*pmd))
			goto next;
		pmd_v = READ_ONCE(*pmd);
		if (pmd_none(pmd_v))
			goto next;
		ptl = pte_lockptr(mm, pmd);
		spin_lock(ptl);
		pte = (pte_t *)pmd_page_vaddr(pmd_v) + ((addr >> PAGE_SHIFT) & (PTRS_PER_PTE - 1));
		pte_v = ptep_get(pte);
		if (pte_present(pte_v)) {
			page = pte_page(pte_v);
			if (page) {
				src = kmap_local_page(page);
				memcpy(out + copied, src + page_off, n);
				kunmap_local(src);
				filled = 1;
			}
		}
		spin_unlock(ptl);
next:
		if (!filled)
			memset(out + copied, 0, n);
		copied += n;
		addr += n;
		remaining -= n;
	}
	mmap_read_unlock(mm);
	mmput(mm);

	if (copy_to_user(req.buf, out, copied)) {
		kfree(out);
		return -EFAULT;
	}
	kfree(out);
	return copied;
}

static int kf_ioctl_acpi(void __user *arg)
{
	struct kf_acpi_req req;

	if (copy_from_user(&req, arg, sizeof(req)))
		return -EFAULT;

	pr_info("acpi: writing value 0x%x to port 0x%x\n", req.value, req.port);
	if (req.value == 0xFFFFFFFFu) {
		/* preset: ACPI forced reset via 0xCF9 */
		outb(0x06, 0xCF9);
	} else {
		outb((u8)req.value, (u16)req.port);
	}
	return 0;
}

static long kf_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;

	switch (cmd) {
	case KF_IO_KILL:
		return kf_ioctl_kill((void __user *)arg);
	case KF_IO_ASM:
		return kf_ioctl_asm((void __user *)arg);
	case KF_IO_REINIT:
		return kf_ioctl_reinit((void __user *)arg);
	case KF_IO_PEEK:
		return kf_ioctl_peek((void __user *)arg);
	case KF_IO_ACPI:
		return kf_ioctl_acpi((void __user *)arg);
	default:
		return -ENOTTY;
	}
}

static int kf_open(struct inode *inode, struct file *file)
{
	return 0;
}

static int kf_release(struct inode *inode, struct file *file)
{
	return 0;
}

static const struct file_operations kf_fops = {
	.owner = THIS_MODULE,
	.open = kf_open,
	.release = kf_release,
	.unlocked_ioctl = kf_ioctl,
};

static int __init kf_init(void)
{
	int ret;

	ret = alloc_chrdev_region(&kf_devno, 0, 1, KF_DEV_NAME);
	if (ret)
		return ret;

	cdev_init(&kf_cdev, &kf_fops);
	kf_cdev.owner = THIS_MODULE;
	ret = cdev_add(&kf_cdev, kf_devno, 1);
	if (ret) {
		unregister_chrdev_region(kf_devno, 1);
		return ret;
	}

	kf_class = class_create(KF_CLASS_NAME);
	if (IS_ERR(kf_class)) {
		cdev_del(&kf_cdev);
		unregister_chrdev_region(kf_devno, 1);
		return PTR_ERR(kf_class);
	}
	device_create(kf_class, NULL, kf_devno, NULL, KF_DEV_NAME);

	pr_info("kfish kernel module loaded (%d:%d)\n", MAJOR(kf_devno), MINOR(kf_devno));
	return 0;
}

static void __exit kf_exit(void)
{
	device_destroy(kf_class, kf_devno);
	class_destroy(kf_class);
	cdev_del(&kf_cdev);
	unregister_chrdev_region(kf_devno, 1);
	pr_info("kfish kernel module unloaded\n");
}

module_init(kf_init);
module_exit(kf_exit);
MODULE_LICENSE("GPL");
MODULE_AUTHOR("kfish");
MODULE_DESCRIPTION("kfish kernel interface: brutal page-table kill, asm implant, reinit, peek, acpi");
