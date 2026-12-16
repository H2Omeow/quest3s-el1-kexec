#!/usr/bin/env python3
"""R73z59: bring the display PLL0 up from reset after a handoff.

R73 finds PLL0 in RUN with L=0x55, so clk_lucid_evo_pll_configure() skips it; its lock
flag then drops in ~16% of reads (z55..z58) while stock with the screen on reads locked
4000/4000 times. Stock left it in RUN and the block was power collapsed with the screen
off. Park the MDP root clock on XO and put PLL0 into reset before the normal configure,
so the clock framework calibrates it like on a cold boot. dispcc0-anorak.pll_cold=0 disables."""
F = '/var/tmp/quest-r73/r73src/drivers/clk/qcom/dispcc0-anorak.c'
s = open(F).read(); assert 'r73_pll_cold' not in s
def sub(o, n):
    global s
    assert s.count(o) == 1, (s.count(o), o[:80]); s = s.replace(o, n)
sub('static int disp_cc_0_anorak_probe(', '''static bool r73_pll_cold = true;
module_param_named(pll_cold, r73_pll_cold, bool, 0444);
MODULE_PARM_DESC(pll_cold, "Reset an inherited, running PLL0 before configuring it");

static u32 r73_cc(struct regmap *m, u32 off)
{
	u32 v = 0;

	regmap_read(m, off, &v);
	return v;
}

static void r73_pll0_show(struct regmap *m, const char *tag)
{
	u32 i, bad = 0;

	for (i = 0; i < 1000; i++) {
		bad += !(r73_cc(m, 0x0) & BIT(31));
		udelay(5);
	}
	pr_warn("R73_PLL0 %s mode=%#x op=%#x st=%#x l=%#x a=%#x usr=%#x/%#x cfg=%#x/%#x/%#x test=%#x/%#x/%#x unlocked=%u/1000 mdp_rcg=%#x/%#x misc=%#x\\n",
		tag, r73_cc(m, 0x0), r73_cc(m, 0x4), r73_cc(m, 0xc), r73_cc(m, 0x10),
		r73_cc(m, 0x14), r73_cc(m, 0x18), r73_cc(m, 0x1c), r73_cc(m, 0x20),
		r73_cc(m, 0x24), r73_cc(m, 0x28), r73_cc(m, 0x2c), r73_cc(m, 0x30),
		r73_cc(m, 0x34), bad, r73_cc(m, 0x80dc), r73_cc(m, 0x80e0), r73_cc(m, 0xf000));
}

static void r73_pll0_cold(struct regmap *m)
{
	u32 old = r73_cc(m, 0x80e0);
	int i;

	r73_pll0_show(m, "inherited");
	if (!r73_pll_cold || (r73_cc(m, 0x4) & 1) == 0)
		return;
	/* MDP root clock to XO, divider 1 */
	regmap_write(m, 0x80e0, 0);
	regmap_update_bits(m, 0x80dc, BIT(0), BIT(0));
	for (i = 0; i < 500 && (r73_cc(m, 0x80dc) & BIT(0)); i++)
		udelay(1);
	if (r73_cc(m, 0x80dc) & BIT(0)) {
		pr_err("R73_PLL0 mdp rcg switch stuck cmd=%#x, PLL left alone\\n", r73_cc(m, 0x80dc));
		regmap_write(m, 0x80e0, old);
		return;
	}
	regmap_update_bits(m, 0x0, BIT(0), 0);	/* PLL_OUTCTRL */
	regmap_update_bits(m, 0x18, 0x7, 0);	/* outputs */
	regmap_write(m, 0x4, 0);		/* standby */
	regmap_update_bits(m, 0x0, BIT(2), 0);	/* PLL_RESET_N */
	mb();
	udelay(100);
	r73_pll0_show(m, "reset");
}

static int disp_cc_0_anorak_probe(''')
sub('	clk_lucid_evo_pll_configure(&mdss_0_disp_cc_pll0, regmap, &mdss_0_disp_cc_pll0_config);\n',
    '	r73_pll0_cold(regmap);\n	clk_lucid_evo_pll_configure(&mdss_0_disp_cc_pll0, regmap, &mdss_0_disp_cc_pll0_config);\n	r73_pll0_show(regmap, "configured");\n')
if '#include <linux/delay.h>' not in s:
    sub('#include <linux/clk-provider.h>\n', '#include <linux/clk-provider.h>\n#include <linux/delay.h>\n')
open(F, 'w').write(s); print('patched')
