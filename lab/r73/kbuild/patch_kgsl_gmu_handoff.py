#!/usr/bin/env python3
"""R73: GMU first boot after an EL1 handoff.

r73z32: GMU firmware boots and HFI works, but the first GX perf vote (HFI id
30) is answered with "HFI Error ... GmuPwrGxBwVote", the ack times out and
"RPMH votes timedout" follows, so /dev/kgsl-3d0 cannot be opened.

The stock kernel had booted the GMU once and then put it to sleep
(gen7_rscc_sleep_sequence: RSC handed to the PDC). A fresh kernel takes the
first_boot path, which never runs gen7_rscc_wakeup_sequence (it is gated on
GMU_PRIV_RSCC_SLEEP_DONE and only called from the warm gen7_hwsched_gmu_boot)
and instead rewrites the PDC/RSC ucode of a sequencer that is asleep.

This makes first_boot behave like stock's warm boot when the RSC is found
asleep (RSC_STATUS0_DRV0 bit 16): run the wakeup sequence and do not reload the
PDC/RSC ucode. Everything is printed (R73_GMU). Params (msm_kgsl):
  handoff_rsc_wake   0 = off, 1 = when bit 16 is set (default), 2 = always
  handoff_rsc_reload 1 = still rewrite the PDC/RSC ucode (default 0)
"RPMH votes timedout" now also prints every TCS status.

usage: patch_kgsl_gmu_handoff.py <drivers/gpu/msm dir>
"""
import sys

d = sys.argv[1].rstrip('/')


def patch(name, reps):
    p = d + '/' + name
    s = open(p).read()
    assert 'R73_GMU' not in s, name
    for old, new in reps:
        assert s.count(old) == 1, (name, old[:60])
        s = s.replace(old, new, 1)
    open(p, 'w').write(s)
    print('patched', p)


patch('adreno_gen7_hwsched.c', [
    ('''static int gen7_hwsched_gmu_first_boot(struct adreno_device *adreno_dev)
{
''', '''#include <linux/moduleparam.h>
static unsigned int r73_rsc_wake = 1;
module_param_named(handoff_rsc_wake, r73_rsc_wake, uint, 0644);
static bool r73_rsc_reload;
module_param_named(handoff_rsc_reload, r73_rsc_reload, bool, 0644);

static u32 r73_rscc_read(struct gen7_gmu_device *gmu, u32 offset)
{
	return __raw_readl(gmu->rscc_virt + (offset << 2));
}

/* R73: see patch_kgsl_gmu_handoff.py */
static void r73_gmu_handoff_rsc(struct adreno_device *adreno_dev)
{
	struct kgsl_device *device = KGSL_DEVICE(adreno_dev);
	struct gen7_gmu_device *gmu = to_gen7_gmu(adreno_dev);
	struct device *dev = &gmu->pdev->dev;
	u32 st0, busy, req = 0, ack = 0;
	int ret;

	st0 = r73_rscc_read(gmu, GEN7_GPU_RSCC_RSC_STATUS0_DRV0);
	busy = r73_rscc_read(gmu, GEN7_RSCC_SEQ_BUSY_DRV0);
	gmu_core_regread(device, GEN7_GMU_RSCC_CONTROL_REQ, &req);
	gmu_core_regread(device, GEN7_GMU_RSCC_CONTROL_ACK, &ack);
	dev_warn(dev, "R73_GMU first_boot rsc status0=%#x seq_busy=%#x ctrl_req=%#x ctrl_ack=%#x tcs0=%#x tcs1=%#x wake=%u reload=%d\\n",
		 st0, busy, req, ack,
		 r73_rscc_read(gmu, GEN7_6_0_RSCC_TCS0_DRV0_STATUS),
		 r73_rscc_read(gmu, GEN7_6_0_RSCC_TCS1_DRV0_STATUS),
		 r73_rsc_wake, r73_rsc_reload);
	if (!r73_rsc_wake || (r73_rsc_wake == 1 && !(st0 & BIT(16))))
		return;
	set_bit(GMU_PRIV_RSCC_SLEEP_DONE, &gmu->flags);
	ret = gen7_rscc_wakeup_sequence(adreno_dev);
	clear_bit(GMU_PRIV_RSCC_SLEEP_DONE, &gmu->flags);
	gmu_core_regread(device, GEN7_GMU_RSCC_CONTROL_ACK, &ack);
	dev_warn(dev, "R73_GMU handoff rsc wakeup ret=%d status0=%#x seq_busy=%#x ctrl_ack=%#x\\n",
		 ret, r73_rscc_read(gmu, GEN7_GPU_RSCC_RSC_STATUS0_DRV0),
		 r73_rscc_read(gmu, GEN7_RSCC_SEQ_BUSY_DRV0), ack);
	if (ret)
		gmu_core_regwrite(device, GEN7_GMU_RSCC_CONTROL_REQ, 0);
	else if (!r73_rsc_reload)
		set_bit(GMU_PRIV_PDC_RSC_LOADED, &gmu->flags);	/* stock's ucode stays */
}

static int gen7_hwsched_gmu_first_boot(struct adreno_device *adreno_dev)
{
'''),
    ('''	ret = gen7_gmu_enable_clks(adreno_dev);
	if (ret)
		goto gdsc_off;

	ret = gen7_gmu_load_fw(adreno_dev);
	if (ret)
		goto clks_gdsc_off;

	ret = gen7_gmu_itcm_shadow(adreno_dev);
''', '''	ret = gen7_gmu_enable_clks(adreno_dev);
	if (ret)
		goto gdsc_off;

	r73_gmu_handoff_rsc(adreno_dev);

	ret = gen7_gmu_load_fw(adreno_dev);
	if (ret)
		goto clks_gdsc_off;

	ret = gen7_gmu_itcm_shadow(adreno_dev);
'''),
])

patch('adreno_gen7_gmu.c', [
    ('''	if (ret)
		dev_err(&gmu->pdev->dev, "RPMH votes timedout: %d\\n", ret);

	return ret;
''', '''	if (ret) {
		dev_err(&gmu->pdev->dev, "RPMH votes timedout: %d\\n", ret);
		if (adreno_is_gen7_6_0(adreno_dev))
			for (i = 0; i < ARRAY_SIZE(gen7_6_0_rscc_tcsm_drv0_status_reglist); i++)
				dev_err(&gmu->pdev->dev, "R73_GMU tcs%d status=%#x\\n", i,
					__raw_readl(gmu->rscc_virt +
						(gen7_6_0_rscc_tcsm_drv0_status_reglist[i] << 2)));
		dev_err(&gmu->pdev->dev, "R73_GMU rsc status0=%#x seq_busy=%#x\\n",
			__raw_readl(gmu->rscc_virt + (GEN7_GPU_RSCC_RSC_STATUS0_DRV0 << 2)),
			__raw_readl(gmu->rscc_virt + (GEN7_RSCC_SEQ_BUSY_DRV0 << 2)));
	}

	return ret;
'''),
])
