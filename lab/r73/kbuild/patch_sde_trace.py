#!/usr/bin/env python3
"""R73: checkpoints in sde_kms_hw_init so a hard reset can be bisected.

r73z22 died within ~2 ms of msm_drm binding (display CB taken over). Each
checkpoint logs and sleeps so the ACM relay drains before the next step.
Also rate-limits msm_smmu_fault_handler so a fault storm cannot wedge a CPU in
printk. usage: patch_sde_trace.py <techpack/display/msm>
"""
import sys, os

d = sys.argv[1]
p = os.path.join(d, 'sde', 'sde_kms.c')
s = open(p).read()
assert 'R73_SDE' not in s, 'already patched'


def rep(old, new, cnt=1):
    global s
    assert s.count(old) == cnt, (old[:80], s.count(old))
    s = s.replace(old, new)


rep('static int sde_kms_hw_init(struct msm_kms *kms);\n',
    'static int sde_kms_hw_init(struct msm_kms *kms);\n'
    '/* R73: delay after each checkpoint. 150 ms is the only value known to work (r73z28..z32);\n * with 0 the kernel hard-hangs somewhere after "splash regions" (r73z33, r73z34). */\nstatic unsigned int r73_cp_ms = 150;\nmodule_param_named(r73_cp_ms, r73_cp_ms, uint, 0644);\n#define R73_SDE_CP(fmt, ...) do { pr_warn("R73_SDE " fmt "\\n", ##__VA_ARGS__); if (r73_cp_ms) msleep(r73_cp_ms); } while (0)\n')

# _sde_kms_mmu_init
rep('''		aspace = msm_gem_smmu_address_space_create(sde_kms->dev,
			mmu, "sde");''', '''		R73_SDE_CP("mmu_init dom=%d mmu ok", i);
		aspace = msm_gem_smmu_address_space_create(sde_kms->dev,
			mmu, "sde");''')
rep('''		ret = mmu->funcs->set_attribute(mmu, DOMAIN_ATTR_EARLY_MAP,
				 &early_map);''', '''		R73_SDE_CP("mmu_init dom=%d splash mapped, enabling s1 (early_map=0)", i);
		ret = mmu->funcs->set_attribute(mmu, DOMAIN_ATTR_EARLY_MAP,
				 &early_map);
		R73_SDE_CP("mmu_init dom=%d early_map cleared ret=%d", i, ret);''')

# _sde_kms_hw_init_blocks
rep('''	pr_info("sde hardware revision:0x%x\\n", sde_kms->core_rev);
''', '''	pr_info("sde hardware revision:0x%x\\n", sde_kms->core_rev);
	R73_SDE_CP("catalog ok rev=0x%x", sde_kms->core_rev);
''')
rep('''	rc = _sde_kms_mmu_init(sde_kms);
	if (rc) {
		SDE_ERROR("sde_kms_mmu_init failed: %d\\n", rc);''', '''	R73_SDE_CP("power_helper ok");
	rc = _sde_kms_mmu_init(sde_kms);
	R73_SDE_CP("mmu_init rc=%d", rc);
	if (rc) {
		SDE_ERROR("sde_kms_mmu_init failed: %d\\n", rc);''')
rep('''	sde_dbg_init_dbg_buses(dev, sde_kms->core_rev);
''', '''	R73_SDE_CP("reg_dma ok");
	sde_dbg_init_dbg_buses(dev, sde_kms->core_rev);
''')
rep('''	sde_kms->rm_init = true;
''', '''	sde_kms->rm_init = true;
	R73_SDE_CP("rm_init ok");
''')
rep('''		ret = sde_rm_cont_splash_res_init(priv, &sde_kms->rm,
				&sde_kms->splash_data, sde_kms->catalog);
''', '''		R73_SDE_CP("hw_intr ok, cont_splash_res_init regions=%d displays=%d",
			   sde_kms->splash_data.num_splash_regions, display_count);
		ret = sde_rm_cont_splash_res_init(priv, &sde_kms->rm,
				&sde_kms->splash_data, sde_kms->catalog);
		R73_SDE_CP("cont_splash_res_init ret=%d en0=%d", ret,
			   display_count ? sde_kms->splash_data.splash_display[0].cont_splash_enabled : -1);
''')
rep('''	sde_kms->hw_mdp = sde_rm_get_mdp(&sde_kms->rm);
''', '''	R73_SDE_CP("get_mdp");
	sde_kms->hw_mdp = sde_rm_get_mdp(&sde_kms->rm);
''')
rep('''	if (sde_kms->catalog->uidle_cfg.uidle_rev) {
		sde_kms->hw_uidle''', '''	R73_SDE_CP("vbif ok");
	if (sde_kms->catalog->uidle_cfg.uidle_rev) {
		sde_kms->hw_uidle''')

# sde_kms_hw_init
rep('''	rc = _sde_kms_hw_init_ioremap(sde_kms, platformdev);
	if (rc)
		goto error;
''', '''	R73_SDE_CP("hw_init begin");
	rc = _sde_kms_hw_init_ioremap(sde_kms, platformdev);
	R73_SDE_CP("ioremap rc=%d", rc);
	if (rc)
		goto error;
''')
rep('''	rc = _sde_kms_hw_init_blocks(sde_kms, dev, priv);
	if (rc)
		goto error;
''', '''	R73_SDE_CP("splash regions=%d displays=%d", sde_kms->splash_data.num_splash_regions,
		   sde_kms->splash_data.num_splash_displays);
	/* R73z34: without the old per-checkpoint msleep(150)s the kernel hard-hangs
	 * right here (r73z33: last line was the one above; the next step reads the
	 * MDSS hw version register). >=450 ms after bind it works (r73z28..z32). */
	R73_SDE_CP("pre-catalog power_enabled=%d rpm_active=%d cp_ms=%u",
		   sde_kms_power_resource_is_enabled(dev), pm_runtime_active(dev->dev), r73_cp_ms);
	rc = _sde_kms_hw_init_blocks(sde_kms, dev, priv);
	R73_SDE_CP("blocks rc=%d", rc);
	if (rc)
		goto error;
''')
rep('''	sde_kms_handle_power_event(SDE_POWER_EVENT_POST_ENABLE, sde_kms);
	sde_kms->power_event''', '''	R73_SDE_CP("post_enable event");
	sde_kms_handle_power_event(SDE_POWER_EVENT_POST_ENABLE, sde_kms);
	R73_SDE_CP("post_enable done");
	sde_kms->power_event''')
if '#include <linux/delay.h>' not in s:
    rep('#include <linux/debugfs.h>\n', '#include <linux/debugfs.h>\n#include <linux/delay.h>\n')
open(p, 'w').write(s)

q = os.path.join(d, 'msm_smmu.c')
t = open(q).read()
old = '''	SDE_EVT32(iova, flags);
	DRM_ERROR("trigger dump, iova=0x%08lx, flags=0x%x\\n", iova, flags);
	DRM_ERROR("SMMU device:%s", client->dev ? client->dev->kobj.name : "");
'''
assert t.count(old) == 1
t = t.replace(old, '''	SDE_EVT32(iova, flags);
	/* R73: rate limited, a scanout fault storm must not wedge a CPU in printk */
	pr_err_ratelimited("R73_SDE smmu fault dev=%s iova=0x%08lx flags=0x%x\\n",
			   client->dev ? client->dev->kobj.name : "", iova, flags);
''')
open(q, 'w').write(t)
print('patched')
