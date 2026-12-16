// SPDX-License-Identifier: GPL-2.0
/* R73 diagnostic: hold most free memory during early boot, filled with an address-based
 * pattern, and report every page that something else writes to (address + contents).
 * Frees everything at free_at seconds of uptime. Not for normal images. */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/kthread.h>
#include <linux/delay.h>
#include <linux/mm.h>
#include <linux/sched/clock.h>
#include <linux/module.h>
#include <linux/vmalloc.h>
#include <linux/slab.h>
#include <linux/mutex.h>
#include <asm/cacheflush.h>

static unsigned int leave_mb = 1800, free_at = 14;
module_param(leave_mb, uint, 0444);
module_param(free_at, uint, 0444);

#define MAGIC 0x5237335f4d454d21ULL	/* "R73_MEM!" */
#define ORD (MAX_ORDER - 1)
struct blk { struct page *p; unsigned int order; };
static struct blk *blk;
static unsigned int nblk, maxblk, reports, badpages;

static inline u64 pat(const u64 *v) { return (u64)__pa(v) ^ MAGIC; }

static void check_page(u64 *v, unsigned int pass)
{
	unsigned int i, n = 0, first = 0;
	u64 was;

	for (i = 0; i < PAGE_SIZE / 8; i++)
		if (READ_ONCE(v[i]) != pat(v + i) && !n++)
			first = i;
	if (likely(!n))
		return;
	badpages++;
	was = v[first];
	if (reports++ < 40) {
		for (i = 0; i < PAGE_SIZE; i += 64)	/* reread from memory, not from the cache */
			asm volatile("dc civac, %0" : : "r" ((char *)v + i) : "memory");
		dsb(sy);
		pr_emerg("R73_MW pass=%u pa=%llx first=%x bad_words=%u val=%016llx reread=%016llx next: %016llx %016llx %016llx\n",
			 pass, (u64)__pa(v), first * 8, n, was, READ_ONCE(v[first]),
			 v[(first + 1) & 511], v[(first + 2) & 511], v[(first + 3) & 511]);
	}
	for (i = 0; i < PAGE_SIZE / 8; i++)
		v[i] = pat(v + i);
}

/* Copy of every driver's text, taken when it is about to run, compared every 20 ms.
 * Static keys and ftrace change a few words; a replaced page changes hundreds. */
struct txt { struct list_head l; struct module *m; void *copy; unsigned int size; };
static LIST_HEAD(txts);
static DEFINE_MUTEX(txt_lock);
static unsigned int txt_bad, txt_mods, txt_kb;

/* what static keys, ftrace and alternatives write: nop, b, bl */
static bool txt_patch(u32 w) { return w == 0xd503201f || (w & 0x7c000000) == 0x14000000; }

static void txt_check(struct txt *t, const char *when)
{
	const u32 *now = t->m->core_layout.base, *old = t->copy;
	unsigned int pg, i, n, first;

	for (pg = 0; pg < t->size / PAGE_SIZE; pg++, now += 1024, old += 1024) {
		if (!memcmp(now, old, PAGE_SIZE))
			continue;
		for (i = n = first = 0; i < 1024; i++)
			if (now[i] != old[i] && !(txt_patch(now[i]) && txt_patch(old[i])) && !n++)
				first = i;
		if (n < 24)
			continue;
		if (txt_bad++ < 12)
			pr_emerg("R73_TX %s %s page=%x va=%px pa=%llx diff=%u first=%x now %08x %08x %08x %08x %08x %08x %08x %08x was %08x %08x\n",
				 when, t->m->name, pg, now, (u64)page_to_phys(vmalloc_to_page(now)), n, first * 4,
				 now[first], now[(first + 1) & 1023], now[(first + 2) & 1023], now[(first + 3) & 1023],
				 now[512], now[513], now[514], now[515], old[first], old[512]);
		memcpy((void *)old, now, PAGE_SIZE);	/* report each change once */
	}
}

static int txt_notify(struct notifier_block *nb, unsigned long ev, void *data)
{
	struct module *m = data;
	struct txt *t, *n;

	if (!strncmp(m->name, "r73_", 4))
		return NOTIFY_OK;
	mutex_lock(&txt_lock);
	if (ev == MODULE_STATE_COMING) {
		list_for_each_entry(t, &txts, l)
			txt_check(t, "before_load");
		t = kzalloc(sizeof(*t), GFP_KERNEL);
		if (t) {
			t->m = m;
			t->size = PAGE_ALIGN(m->core_layout.text_size);
			t->copy = vmalloc(t->size);
			if (t->copy) {
				memcpy(t->copy, m->core_layout.base, t->size);
				list_add(&t->l, &txts);
				txt_mods++;
				txt_kb += t->size >> 10;
			} else {
				kfree(t);
			}
		}
	} else if (ev == MODULE_STATE_GOING) {
		list_for_each_entry_safe(t, n, &txts, l)
			if (t->m == m) {
				list_del(&t->l);
				vfree(t->copy);
				kfree(t);
			}
	}
	mutex_unlock(&txt_lock);
	return NOTIFY_OK;
}
static struct notifier_block txt_nb = { .notifier_call = txt_notify, .priority = INT_MAX };

static int tx_thread(void *unused)
{
	unsigned int pass = 0;
	struct txt *t, *n;

	while (local_clock() < free_at * NSEC_PER_SEC) {
		mutex_lock(&txt_lock);
		list_for_each_entry(t, &txts, l)
			txt_check(t, "periodic");
		mutex_unlock(&txt_lock);
		pass++;
		msleep(20);
	}
	unregister_module_notifier(&txt_nb);
	mutex_lock(&txt_lock);
	list_for_each_entry_safe(t, n, &txts, l) {
		list_del(&t->l);
		vfree(t->copy);
		kfree(t);
	}
	mutex_unlock(&txt_lock);
	pr_emerg("R73_TX done passes=%u modules=%u text_kb=%u bad_pages=%u\n", pass, txt_mods, txt_kb, txt_bad);
	return 0;
}

static int mw_thread(void *unused)
{
	unsigned int pass = 0, i, j;

	while (local_clock() < free_at * NSEC_PER_SEC) {
		pass++;
		for (i = 0; i < nblk; i++) {
			u64 *v = page_address(blk[i].p);

			for (j = 0; j < (1U << blk[i].order); j++)
				check_page(v + j * 512, pass);
			cond_resched();
		}
		msleep(100);
	}
	for (i = 0; i < nblk; i++)
		__free_pages(blk[i].p, blk[i].order);
	kvfree(blk);
	blk = NULL;
	pr_emerg("R73_MW done passes=%u bad_pages=%u\n", pass, badpages);
	return 0;
}

static int __init mw_init(void)
{
	unsigned long pages = 0, leave = leave_mb << (20 - PAGE_SHIFT);
	int order = ORD;
	unsigned int i;

	maxblk = 8192;
	blk = kvcalloc(maxblk, sizeof(*blk), GFP_KERNEL);
	if (!blk)
		return -ENOMEM;
	while (nblk < maxblk && global_zone_page_state(NR_FREE_PAGES) > leave) {
		struct page *p = alloc_pages(GFP_KERNEL | __GFP_NOWARN | __GFP_NORETRY | __GFP_SKIP_KASAN_POISON, order);

		if (!p) {
			if (order <= 4)
				break;
			order -= 2;
			continue;
		}
		blk[nblk].p = p;
		blk[nblk++].order = order;
		pages += 1UL << order;
		for (i = 0; i < (512U << order); i++) {
			u64 *v = (u64 *)page_address(p) + i;
			*v = pat(v);
		}
		cond_resched();
	}
	pr_emerg("R73_MW holding %lu MB in %u blocks, free now %lu MB\n", pages >> (20 - PAGE_SHIFT),
		 nblk, global_zone_page_state(NR_FREE_PAGES) >> (20 - PAGE_SHIFT));
	if (!register_module_notifier(&txt_nb))
		kthread_run(tx_thread, NULL, "r73_tx");
	return PTR_ERR_OR_ZERO(kthread_run(mw_thread, NULL, "r73_mw"));
}
module_init(mw_init);
MODULE_LICENSE("GPL");
