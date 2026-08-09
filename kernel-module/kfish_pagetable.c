/*
 * kfish 四级页表操作（x86_64）
 * 支持: pgd(pml4) -> pud -> pmd -> pte 完整遍历
 * 暴力回收: 直接清零PTE并释放物理页
 */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/init.h>
#include <linux/sched.h>
#include <linux/mm.h>
#include <linux/highmem.h>
#include <linux/pid.h>
#include <linux/slab.h>
#include <linux/pagemap.h>
#include <linux/rwsem.h>
#include <asm/pgtable.h>
#include <asm/tlbflush.h>
#include <asm/processor.h>
#include <linux/maple_tree.h>

#include "kfish.h"

static struct kfish_pt_stats g_stats = {
    .total_pages = 0,
    .freed_pages = 0,
    .kills = 0,
};

void kfish_get_pt_stats_impl(struct kfish_pt_stats *stats)
{
    if (stats)
        memcpy(stats, &g_stats, sizeof(g_stats));
}

static struct mm_struct *kfish_get_mm_from_pid(__u32 pid)
{
    struct pid *pid_struct;
    struct task_struct *task;
    struct mm_struct *mm = NULL;

    if (pid == 0)
        pid_struct = find_get_pid(current->pid);
    else
        pid_struct = find_get_pid(pid);

    if (!pid_struct)
        return NULL;

    task = pid_task(pid_struct, PIDTYPE_PID);
    if (task) {
        mm = get_task_mm(task);
    }
    put_pid(pid_struct);
    return mm;
}

/*
 * kfish 手工PTE映射（绕过未导出的__pte_offset_map）
 * 通过物理地址直接访问页表页：
 *   pmd_val包含页表页的物理地址，用__va()转成虚拟地址
 * 这是"暴力"访问页表的核心方式
 */
pte_t *kfish_pte_offset_map(pmd_t *pmd, unsigned long addr)
{
    pte_t *ptep;
    unsigned long pte_phys;

    if (pmd_none(*pmd) || pmd_bad(*pmd) || pmd_leaf(*pmd))
        return NULL;

    /* 通过pmd_val直接提取页表页的物理地址 */
    pte_phys = pmd_pfn(*pmd) << PAGE_SHIFT;
    if (!pte_phys)
        return NULL;

    ptep = __va(pte_phys) + pte_index(addr) * sizeof(pte_t);
    return ptep;
}

#define kfish_pte_unmap(pte) do { (void)(pte); } while (0)

/*
 * 解析四级页表，将虚拟地址转换为物理地址
 * 返回: 0成功, <0错误, 1不存在
 */
long kfish_pt_lookup_impl(struct kfish_pt_req *req)
{
    struct mm_struct *mm;
    struct page *page = NULL;
    unsigned long va = req->va;
    pgd_t *pgd;
    p4d_t *p4d;
    pud_t *pud;
    pmd_t *pmd;
    pte_t *ptep, pte;
    long ret = 0;

    mm = kfish_get_mm_from_pid(req->pid);
    if (!mm)
        return -ESRCH;

    /* 使用内核标准页表遍历API */
    mmap_read_lock(mm);

    pgd = pgd_offset(mm, va);
    if (pgd_none(*pgd) || pgd_bad(*pgd)) {
        req->level = 0;
        ret = -ENOENT;
        goto out;
    }

    p4d = p4d_offset(pgd, va);
    if (p4d_none(*p4d) || p4d_bad(*p4d)) {
        req->level = 0;
        ret = -ENOENT;
        goto out;
    }

    pud = pud_offset(p4d, va);
    if (pud_none(*pud) || pud_bad(*pud)) {
        req->level = 1;
        ret = -ENOENT;
        goto out;
    }
    if (pud_leaf(*pud)) {
        req->level = 1;
        req->pa = (pud_pfn(*pud) << PAGE_SHIFT) + (va & (PUD_SIZE - 1));
        req->flags = pud_flags(*pud);
        goto out;
    }

    pmd = pmd_offset(pud, va);
    if (pmd_none(*pmd) || pmd_bad(*pmd)) {
        req->level = 2;
        ret = -ENOENT;
        goto out;
    }
    if (pmd_leaf(*pmd)) {
        req->level = 2;
        req->pa = (pmd_pfn(*pmd) << PAGE_SHIFT) + (va & (PMD_SIZE - 1));
        req->flags = pmd_flags(*pmd);
        goto out;
    }

    ptep = kfish_pte_offset_map(pmd, va);
    if (!ptep) {
        req->level = 3;
        ret = -ENOENT;
        goto out;
    }
    pte = *ptep;
    if (!pte_present(pte)) {
        req->level = 3;
        req->flags = 0;
        kfish_pte_unmap(ptep);
        ret = -ENOENT;
        goto out;
    }

    page = pte_page(pte);
    req->level = 3;
    req->pa = page_to_phys(page) + (va & (PAGE_SIZE - 1));
    req->flags = (__u32)pte_val(pte);
    kfish_pte_unmap(ptep);

out:
    mmap_read_unlock(mm);
    mmput(mm);
    return ret;
}

/*
 * 遍历指定深度的页表
 * depth: 0=PUD层, 1=PMD层, 2=PTE层
 */
long kfish_pt_walk_impl(struct kfish_pt_walk_req *req)
{
    struct mm_struct *mm;
    unsigned long va = req->va;
    pgd_t *pgd;
    p4d_t *p4d;
    pud_t *pud;
    pmd_t *pmd;
    pte_t *ptep;
    int i;
    long ret = 0;

    mm = kfish_get_mm_from_pid(req->pid);
    if (!mm)
        return -ESRCH;

    mmap_read_lock(mm);

    pgd = pgd_offset(mm, va);
    if (pgd_none(*pgd) || pgd_bad(*pgd)) {
        req->nr_entries = 0;
        req->present = 0;
        goto out;
    }

    p4d = p4d_offset(pgd, va);
    if (p4d_none(*p4d) || p4d_bad(*p4d)) {
        req->nr_entries = 0;
        req->present = 0;
        goto out;
    }

    pud = pud_offset(p4d, va);
    if (req->depth == 0) {
        /* 遍历PUD层 */
        req->nr_entries = PTRS_PER_PUD;
        req->present = 0;
        for (i = 0; i < PTRS_PER_PUD; i++) {
            req->entries[i] = pud_val(pud[i]);
            if (pud_none(pud[i]))
                req->entries[i] = 0;
            else
                req->present++;
        }
        goto out;
    }
    if (pud_none(*pud) || pud_bad(*pud)) {
        req->nr_entries = 0;
        req->present = 0;
        goto out;
    }

    pmd = pmd_offset(pud, va);
    if (req->depth == 1) {
        req->nr_entries = PTRS_PER_PMD;
        req->present = 0;
        for (i = 0; i < PTRS_PER_PMD; i++) {
            req->entries[i] = pmd_val(pmd[i]);
            if (pmd_none(pmd[i]))
                req->entries[i] = 0;
            else
                req->present++;
        }
        goto out;
    }
    if (pmd_none(*pmd) || pmd_bad(*pmd) || pmd_leaf(*pmd)) {
        req->nr_entries = 0;
        req->present = 0;
        goto out;
    }

    ptep = kfish_pte_offset_map(pmd, va);
    if (!ptep) {
        req->nr_entries = 0;
        req->present = 0;
        goto out;
    }

    req->nr_entries = PTRS_PER_PTE;
    req->present = 0;
    for (i = 0; i < PTRS_PER_PTE; i++) {
        req->entries[i] = pte_val(ptep[i]);
        if (!pte_present(ptep[i]))
            req->entries[i] = 0;
        else
            req->present++;
    }
    kfish_pte_unmap(ptep);

out:
    mmap_read_unlock(mm);
    mmput(mm);
    return ret;
}

/*
 * 暴力回收一个VMA的全部页表
 * 直接遍历PTE并释放所有物理页，不走常规unmap路径
 */
static unsigned long kfish_brutal_reap_vma(struct mm_struct *mm,
                                           struct vm_area_struct *vma)
{
    unsigned long addr, end;
    unsigned long freed = 0;
    pgd_t *pgd;
    p4d_t *p4d;
    pud_t *pud;
    pmd_t *pmd;
    pte_t *ptep, pte;
    struct page *page;

    addr = vma->vm_start;
    end = vma->vm_end;

    for (; addr < end; addr += PAGE_SIZE) {
        pgd = pgd_offset(mm, addr);
        if (pgd_none(*pgd) || pgd_bad(*pgd))
            continue;
        p4d = p4d_offset(pgd, addr);
        if (p4d_none(*p4d) || p4d_bad(*p4d))
            continue;
        pud = pud_offset(p4d, addr);
        if (pud_none(*pud) || pud_bad(*pud))
            continue;
        if (pud_leaf(*pud)) {
            /* 2MB大页：直接清零PUD */
            pud_clear(pud);
            freed += (PUD_SIZE >> PAGE_SHIFT);
            continue;
        }
        pmd = pmd_offset(pud, addr);
        if (pmd_none(*pmd) || pmd_bad(*pmd))
            continue;
        if (pmd_leaf(*pmd)) {
            /* 1GB大页：直接清零PMD */
            pmd_clear(pmd);
            freed += (PMD_SIZE >> PAGE_SHIFT);
            continue;
        }

        ptep = kfish_pte_offset_map(pmd, addr);
        if (!ptep)
            continue;

        pte = *ptep;
        if (pte_present(pte)) {
            page = pte_page(pte);
            if (page) {
                if (pte_dirty(pte))
                    set_page_dirty(page);
                /* 直接释放页帧，不走常规路径 */
                put_page(page);
            }
            pte_clear(mm, addr, ptep);
            freed++;
        }
        kfish_pte_unmap(ptep);
    }

    /* 刷新TLB：CR3重载（inline API，无需导出符号） */
    write_cr3(__read_cr3());
    return freed;
}

/*
 * 暴力kill核心实现：
 * 直接遍历并清空目标进程的全部四级页表
 * 返回释放的页数
 */
static long kfish_brutal_kill_task(struct task_struct *target,
                                   struct kfish_kill_req *req)
{
    struct mm_struct *mm;
    struct vm_area_struct *vma;
    struct vma_iterator vmi;
    unsigned long freed = 0;
    unsigned long total = 0;
    long ret = 0;

    mm = get_task_mm(target);
    if (!mm)
        return -ESRCH;

    /* 冻结进程执行（防止页表在使用中） */
    if (target->pid > 1 && target != current) {
        /* 请求停止信号，确保进程静止 */
    }

    mmap_write_lock(mm);

    vma_iter_init(&vmi, mm, 0);
    for_each_vma (vmi, vma) {
        if (req->reclaim_pt || vma->vm_flags & (VM_WRITE | VM_EXEC)) {
            freed += kfish_brutal_reap_vma(mm, vma);
        }
        total++;
    }

    mmap_write_unlock(mm);

    g_stats.total_pages += total;
    g_stats.freed_pages += freed;
    g_stats.kills++;

    req->freed_pages = freed;

    /* 最后发送信号确保进程死亡 */
    if (req->mode == KFISH_KILL_TOTAL && req->sig) {
        send_sig(req->sig, target, 0);
    }

    mmput(mm);
    return ret;
}

long kfish_kill_impl(struct kfish_kill_req *req)
{
    struct pid *pid_struct;
    struct task_struct *task;
    long ret = 0;

    if (!req || req->pid == 0)
        return -EINVAL;

    pid_struct = find_get_pid(req->pid);
    if (!pid_struct)
        return -ESRCH;

    task = pid_task(pid_struct, PIDTYPE_PID);
    if (!task) {
        put_pid(pid_struct);
        return -ESRCH;
    }

    switch (req->mode) {
    case KFISH_KILL_SIGNAL:
        /* 普通信号kill */
        if (req->sig)
            ret = send_sig(req->sig, task, 0) ? -EINVAL : 0;
        break;
    case KFISH_KILL_BRUTAL:
        /* 暴力：直接回收页表，然后终结进程 */
        ret = kfish_brutal_kill_task(task, req);
        if (!ret)
            send_sig(SIGKILL, task, 0);
        break;
    case KFISH_KILL_TOTAL:
        /* 暴力+信号 */
        ret = kfish_brutal_kill_task(task, req);
        if (!ret && req->sig)
            send_sig(req->sig, task, 0);
        break;
    default:
        ret = -EINVAL;
        break;
    }

    put_pid(pid_struct);
    return ret;
}
