#!/usr/bin/env python3
"""R73: take the display RSC out of the mode-2 state stock left it in.

Stock hands off with the display off, i.e. with the display RSC in mode-2 (GDSC and MDP
clocks under RSC hardware control). A fresh sde_rsc driver starts with power_collapse=false
and never runs the mode-2 exit, yet sde_kms_hw_init reads MDP registers right away.
r73z33..z36 hard-hang at the first CTL register read; r73z32 got through by luck.

At probe: print the RSC state before and after the driver's own init, and when the wrapper
still shows a mode-2 request (WRAPPER_CTRL bit 3) or PWR_CTRL bit 12, run the driver's own
mode-2 exit into the clk state (solver off).

Param (msm_drm): r73_rsc_mode2_exit = 0 off, 1 when the hw looks collapsed (default), 2 always.
usage: patch_sde_rsc_handoff.py <sde_rsc.c>
"""
import sys

p = sys.argv[1]
s = open(p).read()
assert 'R73_RSC' not in s


def rep(old, new):
    global s
    assert s.count(old) == 1, old[:60]
    s = s.replace(old, new, 1)


rep('''#include "sde_rsc_priv.h"
''', '''#include "sde_rsc_priv.h"
#include "sde_rsc_hw.h"
''')

rep('''static int sde_rsc_probe(struct platform_device *pdev)
{
''', '''static unsigned int r73_rsc_mode2_exit = 1;
module_param_named(r73_rsc_mode2_exit, r73_rsc_mode2_exit, uint, 0644);
static u32 r73_rsc_pre_pwr[MAX_RSC_COUNT], r73_rsc_pre_wctl[MAX_RSC_COUNT];

static void r73_rsc_dump(struct sde_rsc_priv *rsc, int index, const char *tag)
{
	u32 pwr = dss_reg_r(&rsc->wrapper_io, SDE_RSCC_PWR_CTRL, rsc->debug_mode);
	u32 wctl = dss_reg_r(&rsc->wrapper_io, SDE_RSCC_WRAPPER_CTRL, rsc->debug_mode);

	pr_warn("R73_RSC%d %s pwr_ctrl=%#x wrap_ctrl=%#x ovr=%#x ovr2=%#x seq_busy=%#x pc=%#x st0=%#x st1=%#x st2=%#x modes_en=%#x solver_ovr=%#x\\n",
		index, tag, pwr, wctl,
		dss_reg_r(&rsc->wrapper_io, SDE_RSCC_WRAPPER_OVERRIDE_CTRL, rsc->debug_mode),
		dss_reg_r(&rsc->wrapper_io, SDE_RSCC_WRAPPER_OVERRIDE_CTRL2, rsc->debug_mode),
		dss_reg_r(&rsc->drv_io, SDE_RSCC_SEQ_BUSY_DRV0, rsc->debug_mode),
		dss_reg_r(&rsc->drv_io, SDE_RSCC_SEQ_PROGRAM_COUNTER, rsc->debug_mode),
		dss_reg_r(&rsc->drv_io, SDE_RSCC_SOLVER_STATUS0_DRV0, rsc->debug_mode),
		dss_reg_r(&rsc->drv_io, SDE_RSCC_SOLVER_STATUS1_DRV0, rsc->debug_mode),
		dss_reg_r(&rsc->drv_io, SDE_RSCC_SOLVER_STATUS2_DRV0, rsc->debug_mode),
		dss_reg_r(&rsc->drv_io, SDE_RSC_SOLVER_SOLVER_MODES_ENABLED_DRV0, rsc->debug_mode),
		dss_reg_r(&rsc->drv_io, SDE_RSCC_SOLVER_OVERRIDE_CTRL_DRV0, rsc->debug_mode));
	if (index >= 0 && index < MAX_RSC_COUNT && !strcmp(tag, "pre-init")) {
		r73_rsc_pre_pwr[index] = pwr;
		r73_rsc_pre_wctl[index] = wctl;
	}
}

/* Called at the end of probe, with the event list initialised and resources off. */
static void r73_rsc_handoff(struct sde_rsc_priv *rsc, int index)
{
	u32 pwr, wctl;
	bool collapsed;
	int rc;

	if (sde_rsc_resource_enable(rsc)) {
		pr_warn("R73_RSC%d handoff: resource enable failed\\n", index);
		return;
	}
	r73_rsc_dump(rsc, index, "post-init");
	pwr = dss_reg_r(&rsc->wrapper_io, SDE_RSCC_PWR_CTRL, rsc->debug_mode);
	wctl = dss_reg_r(&rsc->wrapper_io, SDE_RSCC_WRAPPER_CTRL, rsc->debug_mode);
	collapsed = ((pwr | r73_rsc_pre_pwr[index]) & BIT(POWER_CTRL_BIT_12)) ||
		    ((wctl | r73_rsc_pre_wctl[index]) & BIT(3));
	if (r73_rsc_mode2_exit == 2 || (r73_rsc_mode2_exit == 1 && collapsed)) {
		rsc->power_collapse = true;
		rc = rsc->hw_ops.state_update ?
			rsc->hw_ops.state_update(rsc, SDE_RSC_CLK_STATE) : -ENODEV;
		pr_warn("R73_RSC%d handoff mode2 exit rc=%d power_collapse=%d\\n",
			index, rc, rsc->power_collapse);
		rsc->power_collapse = false;
		r73_rsc_dump(rsc, index, "after-exit");
	} else {
		pr_warn("R73_RSC%d handoff: no mode2 exit (mode=%u collapsed=%d)\\n",
			index, r73_rsc_mode2_exit, collapsed);
	}
	sde_rsc_resource_disable(rsc);
}

static int sde_rsc_probe(struct platform_device *pdev)
{
''')

rep('''	if (sde_rsc_timer_calculate(rsc, NULL, SDE_RSC_IDLE_STATE))
		goto sde_rsc_fail;
''', '''	r73_rsc_dump(rsc, index, "pre-init");

	if (sde_rsc_timer_calculate(rsc, NULL, SDE_RSC_IDLE_STATE))
		goto sde_rsc_fail;
''')

rep('''	atomic_set(&rsc->resource_refcount, 0);
''', '''	atomic_set(&rsc->resource_refcount, 0);
	r73_rsc_handoff(rsc, index);
''')

open(p, 'w').write(s)
print('patched', p)
