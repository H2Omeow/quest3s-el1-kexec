#!/usr/bin/env python3
"""R73: leave the GPU PLLs as the stock kernel / GMU left them.

r73z35: with the RSC woken up, the GMU firmware now rejects the first GX vote
with "HFI Error ... HAL_clk_Validate". gpu_cc_pll0 feeds the GX clock and is
run by the GMU firmware; a fresh gpucc probe reconfigures it (L/alpha/config
ctl) because it is not enabled at that moment. Stock's warm GMU boot never does
that, so skip the reconfiguration after a handoff and print what was found.

Param (gpucc_anorak): handoff_keep_plls (default 1).
usage: patch_gpucc_handoff.py <gpucc-anorak.c>
"""
import sys

p = sys.argv[1]
s = open(p).read()
assert 'R73_GPUCC' not in s


def rep(old, new):
    global s
    assert s.count(old) == 1, old[:60]
    s = s.replace(old, new, 1)


rep('''static int gpu_cc_anorak_probe(struct platform_device *pdev)
{
''', '''static bool r73_keep_plls = true;
module_param_named(handoff_keep_plls, r73_keep_plls, bool, 0444);

static void r73_gpucc_dump_pll(struct device *dev, struct regmap *regmap,
			       struct clk_alpha_pll *pll, const char *name)
{
	u32 mode = 0, l = 0, alpha = 0, user = 0, opmode = 0, status = 0;

	regmap_read(regmap, pll->offset + pll->regs[PLL_OFF_MODE], &mode);
	regmap_read(regmap, pll->offset + pll->regs[PLL_OFF_L_VAL], &l);
	regmap_read(regmap, pll->offset + pll->regs[PLL_OFF_ALPHA_VAL], &alpha);
	regmap_read(regmap, pll->offset + pll->regs[PLL_OFF_USER_CTL], &user);
	regmap_read(regmap, pll->offset + pll->regs[PLL_OFF_OPMODE], &opmode);
	regmap_read(regmap, pll->offset + pll->regs[PLL_OFF_STATUS], &status);
	dev_warn(dev, "R73_GPUCC %s mode=%#x l=%#x alpha=%#x user_ctl=%#x opmode=%#x status=%#x keep=%d\\n",
		 name, mode, l, alpha, user, opmode, status, r73_keep_plls);
}

static int gpu_cc_anorak_probe(struct platform_device *pdev)
{
''')

rep('''	clk_lucid_evo_pll_configure(&gpu_cc_pll0, regmap, &gpu_cc_pll0_config);
	clk_lucid_evo_pll_configure(&gpu_cc_pll1, regmap, &gpu_cc_pll1_config);
''', '''	r73_gpucc_dump_pll(&pdev->dev, regmap, &gpu_cc_pll0, "pll0");
	r73_gpucc_dump_pll(&pdev->dev, regmap, &gpu_cc_pll1, "pll1");
	if (!r73_keep_plls) {
		clk_lucid_evo_pll_configure(&gpu_cc_pll0, regmap, &gpu_cc_pll0_config);
		clk_lucid_evo_pll_configure(&gpu_cc_pll1, regmap, &gpu_cc_pll1_config);
	}
''')

open(p, 'w').write(s)
print('patched', p)
