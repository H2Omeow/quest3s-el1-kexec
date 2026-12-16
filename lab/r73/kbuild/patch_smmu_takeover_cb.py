#!/usr/bin/env python3
"""R73: takeover masters reuse their pinned bank through every allocator.

The Adreno impl allocates context banks from the bitmap only (GPU: banks 0/1),
so a kgsl domain attached to an adopted GPU stream fails with -ENOSPC (the
adopted bank's bit is set). For handoff_takeover_devs masters that own a
pinned translating stream, arm_smmu_alloc_context_bank now returns that pinned
bank before consulting the impl, as __arm_smmu_alloc_cb already does.
Applied on top of patch_smmu_takeover.py.
usage: patch_smmu_takeover_cb.py <arm-smmu.c>
"""
import sys

p = sys.argv[1]
s = open(p).read()
assert 'handoff_takeover_devs' in s, 'apply patch_smmu_takeover.py first'
assert 'arm_smmu_handoff_pinned_cb' not in s, 'already patched'


def rep(old, new):
    global s
    assert s.count(old) == 1, old[:70]
    s = s.replace(old, new, 1)


rep('''static int arm_smmu_alloc_context_bank(struct arm_smmu_domain *smmu_domain,
				       struct arm_smmu_device *smmu,
				       struct device *dev, unsigned int start)
{
''', '''static bool arm_smmu_handoff_takeover_dev(struct device *dev);

static int arm_smmu_handoff_pinned_cb(struct device *dev)
{
	struct iommu_fwspec *fwspec = dev_iommu_fwspec_get(dev);
	struct arm_smmu_master_cfg *cfg = dev_iommu_priv_get(dev);
	int i, idx;

	if (!fwspec || !cfg)
		return -ENODEV;
	for_each_cfg_sme(cfg, fwspec, i, idx)
		if (cfg->smmu->s2crs[idx].pinned && cfg->smmu->s2crs[idx].cb_handoff)
			return cfg->smmu->s2crs[idx].cbndx;
	return -ENOENT;
}

static int arm_smmu_alloc_context_bank(struct arm_smmu_domain *smmu_domain,
				       struct arm_smmu_device *smmu,
				       struct device *dev, unsigned int start)
{
	if (arm_smmu_handoff_takeover_dev(dev)) {
		int cb = arm_smmu_handoff_pinned_cb(dev);

		if (cb >= 0) {
			dev_info(dev, "handoff: takeover reuses pinned context bank %d\\n", cb);
			return cb;
		}
	}
''')

open(p, 'w').write(s)
print('patched', p)
