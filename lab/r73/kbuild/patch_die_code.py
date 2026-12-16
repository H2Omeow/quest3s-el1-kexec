#!/usr/bin/env python3
"""R73z66: on an oops, print registers and the code bytes in RAM around pc/lr and at the target of the
last bl. Early oopses in freshly loaded modules (z45/z48/z65) jumped to impossible places; comparing RAM
with the .ko tells corrupted memory from stale instruction fetch. Words are read through the linear map."""
import shutil, sys
src, bak = sys.argv[1:3]; p = src + '/drivers/power/reset/qcom-reboot-reason.c'
s = open(p).read()
if 'r73_code_dump' in s: sys.exit('already patched')
def r(a, b):
    global s
    if s.count(a) != 1: sys.exit('anchor x%d %r' % (s.count(a), a[:50]))
    s = s.replace(a, b)
r('static int r73_die_notify(struct notifier_block *nb, unsigned long val, void *data)\n{', '''static bool r73_word(unsigned long va, u32 *out)
{
	struct page *pg;

	if (va & 3)
		return false;
	if (is_vmalloc_addr((void *)va) || (va >= MODULES_VADDR && va < MODULES_END)) {
		pg = vmalloc_to_page((void *)va);
		if (!pg || !pfn_valid(page_to_pfn(pg)))
			return false;
		*out = *(u32 *)(page_address(pg) + offset_in_page(va));
		return true;
	}
	return false;
}

static void r73_code_dump(const char *what, unsigned long va)
{
	u32 w[8];
	int i, n = 0;
	u64 par;

	va &= ~3UL;
	for (i = 0; i < 8; i++) {
		w[i] = 0;
		if (r73_word(va + 4 * i, &w[i]))
			n++;
	}
	asm volatile("at s1e1r, %1\\n isb\\n mrs %0, par_el1" : "=r" (par) : "r" (va));
	pr_emerg("R73_CODE %s %pS n=%d par=%llx pt=%lx: %08x %08x %08x %08x %08x %08x %08x %08x\\n",
		 what, (void *)va, n, par,
		 n ? (unsigned long)page_to_phys(vmalloc_to_page((void *)va)) : 0UL,
		 w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]);
}

static void r73_oops_detail(struct pt_regs *regs)
{
	unsigned long pc = instruction_pointer(regs), lr = regs->regs[30], tgt;
	u32 bl;
	int i;

	for (i = 0; i < 30; i += 5)
		pr_emerg("R73_REGS x%d: %llx %llx %llx %llx %llx\\n", i, regs->regs[i], regs->regs[i + 1],
			 regs->regs[i + 2], regs->regs[i + 3], regs->regs[i + 4]);
	pr_emerg("R73_REGS sp=%llx pstate=%llx ctr=%llx midr=%llx\\n", regs->sp, regs->pstate,
		 (u64)read_cpuid_cachetype(), (u64)read_cpuid_id());
	r73_code_dump("pc-16", pc - 16);
	r73_code_dump("pc_page", pc & PAGE_MASK);
	r73_code_dump("pc_page-32", (pc & PAGE_MASK) - 32);
	r73_code_dump("lr-16", lr - 16);
	if (r73_word(lr - 4, &bl) && (bl >> 26) == 0x25) {
		tgt = lr - 4 + ((long)sign_extend64(bl & 0x3ffffff, 25) << 2);
		r73_code_dump("bl_target", tgt);
		r73_code_dump("bl_target_page", tgt & PAGE_MASK);
	}
}

static int r73_die_notify(struct notifier_block *nb, unsigned long val, void *data)
{''')
r('''	r73_crumb_at(104, t);
	dump_stack();
''', '''	r73_crumb_at(104, t);
	r73_oops_detail(regs);
	dump_stack();
''')
shutil.copy2(p, bak); open(p, 'w').write(s); print('patched')
