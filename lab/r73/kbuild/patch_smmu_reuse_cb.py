#!/usr/bin/env python3
"""R73: arm_smmu handoff_reuse_cb_devs - keep identity default, reuse pinned bank on attach.

kgsl attaches its own UNMANAGED domain to gfx3d_user; the Adreno impl only
hands banks 0/1 to the GPU stream and both are adopted, so the attach fails
with -ENOSPC. Masters listed here keep the identity default domain (no bank
is touched at probe) but a later domain attach reuses their pinned bank and
rewrites it with this kernel's tables. Applied after patch_smmu_takeover_cb.py.
usage: patch_smmu_reuse_cb.py <arm-smmu.c>
"""
import sys

p = sys.argv[1]
s = open(p).read()
assert 'arm_smmu_handoff_pinned_cb' in s, 'apply patch_smmu_takeover_cb.py first'
assert 'handoff_reuse_cb_devs' not in s, 'already patched'


def rep(old, new):
    global s
    assert s.count(old) == 1, old[:70]
    s = s.replace(old, new, 1)


# generic list matcher; takeover_dev becomes a thin wrapper
rep('''static bool arm_smmu_handoff_takeover_dev(struct device *dev)
{
	const char *p = handoff_takeover_devs, *name = dev_name(dev);
	char tok[64];
''', '''static char *handoff_reuse_cb_devs;
module_param(handoff_reuse_cb_devs, charp, 0444);
MODULE_PARM_DESC(handoff_reuse_cb_devs, "Kernel handoff only: comma separated dev_name substrings of adopted masters that keep the identity default domain but reuse their pinned bank when a domain is attached later.");

static bool arm_smmu_handoff_dev_listed(const char *list, struct device *dev)
{
	const char *p = list, *name = dev_name(dev);
	char tok[64];
''')
rep('''	return false;
}

static int arm_smmu_def_domain_type(struct device *dev)
{''', '''	return false;
}

static bool arm_smmu_handoff_takeover_dev(struct device *dev)
{
	return arm_smmu_handoff_dev_listed(handoff_takeover_devs, dev);
}

static bool arm_smmu_handoff_reuse_cb_dev(struct device *dev)
{
	return arm_smmu_handoff_dev_listed(handoff_reuse_cb_devs, dev);
}

static int arm_smmu_def_domain_type(struct device *dev)
{''')
rep('''static bool arm_smmu_handoff_takeover_dev(struct device *dev);
''', '''static bool arm_smmu_handoff_takeover_dev(struct device *dev);
static bool arm_smmu_handoff_reuse_cb_dev(struct device *dev);
''')
rep('''	if (arm_smmu_handoff_takeover_dev(dev)) {
		int cb = arm_smmu_handoff_pinned_cb(dev);
''', '''	if (arm_smmu_handoff_takeover_dev(dev) || arm_smmu_handoff_reuse_cb_dev(dev)) {
		int cb = arm_smmu_handoff_pinned_cb(dev);
''')
open(p, 'w').write(s)
print('patched', p)
