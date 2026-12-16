#!/usr/bin/env python3
"""R73: print the dispcc0 state during sde_kms_hw_init and guard the first MDP read.

Applies on top of patch_sde_trace.py. Reads DISP_CC_0 (0xaf00000) directly: PLL modes, the
MDP/AHB RCGs, the branch CBCRs (bit 31 = clock off), both MDSS GDSCRs (bit 31 = powered) and
MISC_CMD (bit 4 = hardware gating of the MDP clocks). Right before the first CTL register
read (sde_rm_cont_splash_res_init), if the MDP core clock or the GDSC reads off, it turns
the hardware gating off and, failing that, skips the read instead of hard-hanging.
usage: patch_sde_ccguard.py <sde_kms.c>
"""
import sys

p = sys.argv[1]
s = open(p).read()
assert 'R73_SDE_CP' in s and 'r73_sde_cc_check' not in s


def rep(old, new):
    global s
    assert s.count(old) == 1, old[:60]
    s = s.replace(old, new, 1)


rep('''#define R73_SDE_CP(fmt, ...)''', '''static void __iomem *r73_cc_base;
#define r73_cc_r(off) readl_relaxed(r73_cc_base + (off))
/* true when the MDP core clock and the MDSS core GDSC both read as on */
static bool r73_sde_cc_check(const char *tag, bool print)
{
	u32 mdp, gdsc;

	if (!r73_cc_base)
		r73_cc_base = ioremap(0xaf00000, 0x20000);
	if (!r73_cc_base)
		return true;
	mdp = r73_cc_r(0x800c);
	gdsc = r73_cc_r(0x9000);
	if (print)
		pr_warn("R73_SDE cc %s pll0=%#x/%#x/%#x pll1=%#x mdp_rcg=%#x/%#x ahb_rcg=%#x/%#x mdp=%#x lut=%#x vsync=%#x ahb=%#x ngdsc_ahb=%#x rscc_ahb=%#x gdsc=%#x int2=%#x misc=%#x\\n",
			tag, r73_cc_r(0x0), r73_cc_r(0x4), r73_cc_r(0x10), r73_cc_r(0x1000),
			r73_cc_r(0x80dc), r73_cc_r(0x80e0), r73_cc_r(0x82ec), r73_cc_r(0x82f0),
			mdp, r73_cc_r(0x8018), r73_cc_r(0x8024), r73_cc_r(0x80a8),
			r73_cc_r(0xc004), r73_cc_r(0xc00c), gdsc, r73_cc_r(0xb000),
			r73_cc_r(0xf000));
	return !(mdp & BIT(31)) && (gdsc & BIT(31));
}

#define R73_SDE_CP(fmt, ...)''')

rep('''	R73_SDE_CP("pre-catalog power_enabled''', '''	r73_sde_cc_check("pre-catalog", true);
	R73_SDE_CP("pre-catalog power_enabled''')

rep('''	R73_SDE_CP("rm_init ok");''', '''	r73_sde_cc_check("rm_init", true);
	R73_SDE_CP("rm_init ok");''')

rep('''		ret = sde_rm_cont_splash_res_init(priv, &sde_kms->rm,
				&sde_kms->splash_data, sde_kms->catalog);
''', '''		if (!r73_sde_cc_check("pre-ctl", true) && r73_cc_base) {
			writel_relaxed(r73_cc_r(0xf000) & ~0x10, r73_cc_base + 0xf000);
			wmb(); /* hardware gating of the MDP clocks off */
			usleep_range(500, 1000);
			r73_sde_cc_check("ungated", true);
		}
		if (r73_cp_ms)
			msleep(40);
		if (r73_sde_cc_check("final", false)) {
			ret = sde_rm_cont_splash_res_init(priv, &sde_kms->rm,
				&sde_kms->splash_data, sde_kms->catalog);
		} else {
			pr_warn("R73_SDE mdp clock or gdsc off, skipping the cont splash probe\\n");
			ret = 0;
		}
''')

open(p, 'w').write(s)
print('patched', p)
