// SPDX-License-Identifier: GPL-2.0
/*
 * Find free pages that read and write normally but do not execute, and keep them allocated.
 *
 * Stock shares pages with other VMs (DSP, SMMU, ...) through hyp_assign and keeps only read/write
 * for itself. After the EL1 handoff those stage 2 permissions stay, and R73 sees plain free RAM.
 * When module text lands on such a page the CPU slides over the whole page without executing it.
 *
 * Every page gets "ret" at offset 0 and "mov x0,#1; ret" near its end, pages are mapped executable
 * back to back, and each page is entered near its end with x0=0. A good page returns 1. A page that
 * does not execute is slid over into the next good page, whose first instruction returns 0.
 */
#include <linux/module.h>
#include <linux/kthread.h>
#include <linux/mm.h>
#include <linux/slab.h>
#include <linux/vmalloc.h>
#include <linux/sort.h>
#include <linux/completion.h>
#include <linux/delay.h>
#include <asm/cacheflush.h>

static unsigned int leave_mb = 150, threads = 6, trace = 0;
static bool keep = true;
module_param(leave_mb, uint, 0444);
module_param(threads, uint, 0444);
module_param(trace, uint, 0444);
module_param(keep, bool, 0444);
static unsigned long scanned, bad, total_mb;
module_param(scanned, ulong, 0444);
module_param(bad, ulong, 0444);

#define ORD 10
#define ENTRY 0xfe0
struct blk { struct page *p; unsigned int ord; };
static struct blk *blk;
static unsigned int nblk;
static atomic_t next_blk = ATOMIC_INIT(0), left;
static DECLARE_COMPLETION(all_done);
static DEFINE_SPINLOCK(bad_lock);
#define MAXBAD 65536
static u32 *badpfn;
static struct page *tail;	/* kernel image page copy that ends every mapping */

static void put_code(void *v)
{
	u32 *w = v;

	w[0] = 0xd503245f;			/* bti c */
	w[1] = 0xd65f03c0;			/* ret */
	w[ENTRY / 4] = 0xd503245f;		/* bti c */
	w[ENTRY / 4 + 1] = 0xd2800020;		/* mov x0, #1 */
	w[ENTRY / 4 + 2] = 0xd65f03c0;		/* ret */
	w[ENTRY / 4 + 3] = 0xd503201f;		/* nop */
}

/* x0 in/out only; everything a slide could run into is one of the instructions above */
static noinline unsigned long enter(void *fn)
{
	register unsigned long x0 asm("x0") = 0;
	register void *x9 asm("x9") = fn;

	asm volatile("blr x9" : "+r" (x0), "+r" (x9) : : "x30", "memory", "cc");
	return x0;
}

/* init_mm is not exported: walk from TTBR1 */
static pte_t *kpte(unsigned long a)
{
	pgd_t *pgd = (pgd_t *)__va(read_sysreg(ttbr1_el1) & GENMASK_ULL(47, 12)) + pgd_index(a);
	p4d_t *p4d = p4d_offset(pgd, a);
	pud_t *pud = pud_offset(p4d, a);
	pmd_t *pmd;

	if (pud_none(READ_ONCE(*pud)) || pud_sect(READ_ONCE(*pud)))
		return NULL;
	pmd = pmd_offset(pud, a);
	if (pmd_none(READ_ONCE(*pmd)) || pmd_sect(READ_ONCE(*pmd)))
		return NULL;
	return pte_offset_kernel(pmd, a);
}

static int make_x(unsigned long a, unsigned int n)
{
	for (; n--; a += PAGE_SIZE) {
		pte_t *p = kpte(a);

		if (!p || !pte_valid(READ_ONCE(*p)))
			return -EFAULT;
		set_pte(p, __pte((pte_val(READ_ONCE(*p)) & ~PTE_PXN) | PTE_RDONLY));
	}
	return 0;
}

/* vmap() always adds PXN, so clear it in the new PTEs before the first access */
static void *map_x(struct page **pg, unsigned int n)
{
	void *v = vmap(pg, n, VM_MAP, PAGE_KERNEL);

	if (v && make_x((unsigned long)v, n)) {
		vunmap(v);
		v = NULL;
	}
	if (v) {
		flush_tlb_kernel_range((unsigned long)v, (unsigned long)v + ((unsigned long)n << PAGE_SHIFT));
		__flush_icache_range((unsigned long)v, (unsigned long)v + ((unsigned long)n << PAGE_SHIFT));
	}
	return v;
}

static void scan(struct page *p, unsigned int ord, struct page **pg)
{
	unsigned int i, n = 1 << ord;
	void *v;

	for (i = 0; i < n; i++) {
		pg[i] = p + i;
		clear_page(page_address(p + i));	/* zero = undefined instruction, never a silent slide */
		put_code(page_address(p + i));
	}
	pg[n] = tail;
	v = map_x(pg, n + 1);
	if (!v)
		return;
	for (i = 0; i < n; i++) {
		if (likely(enter(v + i * PAGE_SIZE + ENTRY) == 1))
			continue;
		spin_lock(&bad_lock);
		if (bad < MAXBAD)
			badpfn[bad] = page_to_pfn(p + i);
		bad++;
		SetPageOwnerPriv1(p + i);
		spin_unlock(&bad_lock);
	}
	vunmap(v);
	spin_lock(&bad_lock);
	scanned += n;
	spin_unlock(&bad_lock);
}

static int worker(void *unused)
{
	struct page **pg = kmalloc_array((1 << ORD) + 1, sizeof(*pg), GFP_KERNEL);
	unsigned int i;

	while (pg && (i = atomic_inc_return(&next_blk) - 1) < nblk) {
		if (trace) {
			pr_emerg("R73_XN blk %u pa=%llx bad=%lu\n", i, (u64)page_to_phys(blk[i].p), bad);
			usleep_range(3000, 4000);
		}
		scan(blk[i].p, blk[i].ord, pg);
		cond_resched();
	}
	kfree(pg);
	if (atomic_dec_and_test(&left))
		complete(&all_done);
	return 0;
}

static int cmp32(const void *a, const void *b)
{
	u32 x = *(const u32 *)a, y = *(const u32 *)b;

	return x < y ? -1 : x > y;
}

static int __init xn_init(void)
{
	u64 t0 = ktime_get_ns();
	unsigned int i, j, k, max = (totalram_pages() >> ORD) + 8192, lines = 0, ord = ORD;
	unsigned long pages = 0;
	struct task_struct *t;

	blk = kvcalloc(max, sizeof(*blk), GFP_KERNEL);
	badpfn = kvcalloc(MAXBAD, sizeof(*badpfn), GFP_KERNEL);
	tail = alloc_page(GFP_KERNEL);
	if (!blk || !badpfn || !tail)
		return -ENOMEM;
	put_code(page_address(tail));
	pr_emerg("R73_XN alloc start avail_mb=%ld\n", si_mem_available() >> (20 - PAGE_SHIFT));
	if (trace)
		msleep(300);
	while (nblk < max && si_mem_available() > (long)leave_mb << (20 - PAGE_SHIFT)) {
		struct page *p = alloc_pages(GFP_KERNEL | __GFP_NOWARN | __GFP_NORETRY, ord);

		if (!p) {
			if (ord <= 2)
				break;
			ord--;
			continue;
		}
		split_page(p, ord);
		blk[nblk].ord = ord;
		blk[nblk++].p = p;
		pages += 1UL << ord;
	}
	total_mb = pages >> (20 - PAGE_SHIFT);
	pr_emerg("R73_XN begin hold_mb=%lu\n", total_mb);
	if (trace) {
		msleep(300);
		/* one page of this module's own making first: proves that the method itself works */
		{
			struct page *two[2] = { tail, tail };
			void *v = map_x(two, 2);

			if (v) {
				pr_emerg("R73_XN selftest map ok\n");
				msleep(200);
				pr_emerg("R73_XN selftest result=%lu\n", enter(v + ENTRY));
				msleep(200);
				vunmap(v);
			}
		}
	}
	atomic_set(&left, threads);
	for (i = 0; i < threads; i++) {
		t = kthread_run(worker, NULL, "r73_xn/%u", i);
		if (IS_ERR(t) && atomic_dec_and_test(&left))
			complete(&all_done);
	}
	wait_for_completion(&all_done);

	for (i = 0; i < nblk; i++)
		for (j = 0; j < 1 << blk[i].ord; j++) {
			struct page *p = blk[i].p + j;

			if (PageOwnerPriv1(p)) {
				ClearPageOwnerPriv1(p);
				if (keep)
					continue;	/* never goes back to the allocator */
			}
			__free_page(p);
		}
	k = min_t(unsigned long, bad, MAXBAD);
	sort(badpfn, k, sizeof(*badpfn), cmp32, NULL);
	for (i = 0; i < k; i = j) {
		for (j = i + 1; j < k && badpfn[j] == badpfn[j - 1] + 1; j++)
			;
		if (lines++ < 150)
			pr_emerg("R73_XN bad pa=%llx pages=%u\n", (u64)badpfn[i] << PAGE_SHIFT, j - i);
	}
	pr_emerg("R73_XN done scanned_mb=%lu bad_pages=%lu ranges=%u kept=%d ms=%llu\n",
		 scanned >> (20 - PAGE_SHIFT), bad, lines, keep, div_u64(ktime_get_ns() - t0, NSEC_PER_MSEC));
	kvfree(blk);
	kvfree(badpfn);
	return 0;
}
module_init(xn_init);
MODULE_LICENSE("GPL");
