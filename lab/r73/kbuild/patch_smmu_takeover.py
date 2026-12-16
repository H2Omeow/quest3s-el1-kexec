#!/usr/bin/env python3
"""R73: arm_smmu handoff_takeover_devs - adopted masters that get a real domain.

With handoff_adopt every master whose stream mapping was adopted gets an
IDENTITY default domain so the previous kernel's context bank stays untouched.
Multimedia masters that program their own IOVAs (display, later GPU/video)
cannot work that way: iommu_map() on an identity domain is -EINVAL
(sde: "splash memory smmu map failed:-22"). Devices whose dev_name contains one
of the comma separated handoff_takeover_devs entries skip the identity branch:
they get the normal default domain, which (as for the bootloader splash with
qcom,handoff-smrs) reuses the pinned context bank and rewrites it with this
kernel's page tables. Only for masters that are idle at the handoff.
usage: patch_smmu_takeover.py <arm-smmu.c>
"""
import sys

p = sys.argv[1]
s = open(p).read()
assert 'handoff_takeover_devs' not in s, 'already patched'


def rep(old, new):
    global s
    assert s.count(old) == 1, old[:70]
    s = s.replace(old, new, 1)


rep('''static int arm_smmu_def_domain_type(struct device *dev)
{''', '''static char *handoff_takeover_devs;
module_param(handoff_takeover_devs, charp, 0444);
MODULE_PARM_DESC(handoff_takeover_devs, "Kernel handoff only: comma separated dev_name substrings of adopted masters that get a normal default domain on their pinned bank instead of identity.");
static atomic_t handoff_takeover_cnt = ATOMIC_INIT(0);
static int handoff_takeover_get(char *buf, const struct kernel_param *kp)
{
	return sprintf(buf, "%d\\n", atomic_read(&handoff_takeover_cnt));
}
static const struct kernel_param_ops handoff_takeover_ops = {
	.get = handoff_takeover_get,
};
module_param_cb(handoff_takeover_count, &handoff_takeover_ops, NULL, 0444);

static bool arm_smmu_handoff_takeover_dev(struct device *dev)
{
	const char *p = handoff_takeover_devs, *name = dev_name(dev);
	char tok[64];

	if (!handoff_adopt || !p || !name)
		return false;
	while (*p) {
		const char *e = strchrnul(p, ',');
		size_t n = e - p;

		if (n && n < sizeof(tok)) {
			memcpy(tok, p, n);
			tok[n] = 0;
			if (strstr(name, tok))
				return true;
		}
		p = *e ? e + 1 : e;
	}
	return false;
}

static int arm_smmu_def_domain_type(struct device *dev)
{''')

rep('''	if (handoff_adopt) {
		struct iommu_fwspec *fwspec = dev_iommu_fwspec_get(dev);
		int i, idx;

		if (fwspec) {''', '''	if (arm_smmu_handoff_takeover_dev(dev)) {
		atomic_inc(&handoff_takeover_cnt);
		dev_info(dev, "handoff: adopted stream taken over, normal default domain on its pinned bank\\n");
	} else if (handoff_adopt) {
		struct iommu_fwspec *fwspec = dev_iommu_fwspec_get(dev);
		int i, idx;

		if (fwspec) {''')

open(p, 'w').write(s)
print('patched', p)
