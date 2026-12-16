// SPDX-License-Identifier: GPL-2.0
/* R73 module-text coherency test. 32 pages of 64-byte slots, each returning its own id.
 * Two builds (A/B) use different ids, so stale instructions left from the other one,
 * or a page overwritten in memory, show up as a wrong return value. */
#include <linux/module.h>
#include <linux/kernel.h>
#include <linux/smp.h>
#include <linux/mm.h>
#include <linux/vmalloc.h>

#define SLOTS 2048
asm(
"	.text\n	.balign 4096\n	.global r73xt_base\nr73xt_base:\n"
"	.set i, 0\n	.rept 2048\n"
"	movz	w0, #(i + " __stringify(XT_SEED) ")\n"
"	movk	w0, #" __stringify(XT_SEED) ", lsl #16\n"
"	ret\n	.rept 13\n	nop\n	.endr\n"
"	.set i, i + 1\n	.endr\n"
"	.global r73xt_call\nr73xt_call:\n"	/* plain asm call: no CFI involved */
"	stp	x29, x30, [sp, #-16]!\n	mov	x29, sp\n	blr	x0\n"
"	ldp	x29, x30, [sp], #16\n	ret\n");
extern const u32 r73xt_base[];
asmlinkage u32 r73xt_call(const void *fn);

static atomic_t bad_x = ATOMIC_INIT(0), bad_d = ATOMIC_INIT(0);

static void xt_run(void *unused)
{
	const u32 *b = READ_ONCE(*(const u32 **)unused);
	u32 i, want, got, w;

	for (i = 0; i < SLOTS; i++) {
		const u32 *s = b + i * 16;

		want = (XT_SEED << 16) | (i + XT_SEED);
		w = READ_ONCE(s[0]);			/* movz w0, #imm16 */
		if (w != (0x52800000u | (((i + XT_SEED) & 0xffff) << 5))) {
			if (atomic_inc_return(&bad_d) < 6)
				pr_emerg("R73_XT DATA cpu=%d slot=%u va=%px pa=%llx word=%08x %08x %08x %08x\n",
					 smp_processor_id(), i, s,
					 (u64)page_to_phys(vmalloc_to_page(s)), s[0], s[1], s[2], s[3]);
			continue;			/* do not execute corrupted memory */
		}
		got = r73xt_call(s);
		if (got != want && atomic_inc_return(&bad_x) < 6)
			pr_emerg("R73_XT EXEC cpu=%d slot=%u va=%px pa=%llx got=%08x want=%08x\n",
				 smp_processor_id(), i, s,
				 (u64)page_to_phys(vmalloc_to_page(s)), got, want);
	}
}

static int __init xt_init(void)
{
	const u32 *b = r73xt_base;

	xt_run(&b);				/* loading CPU first, like a driver's init */
	on_each_cpu(xt_run, &b, 1);
	if (atomic_read(&bad_x) || atomic_read(&bad_d))
		pr_emerg("R73_XT seed=%x BAD exec=%d data=%d\n", XT_SEED,
			 atomic_read(&bad_x), atomic_read(&bad_d));
	return (atomic_read(&bad_x) || atomic_read(&bad_d)) ? -EILSEQ : -EAGAIN; /* never stays loaded */
}
module_init(xt_init);
MODULE_LICENSE("GPL");
