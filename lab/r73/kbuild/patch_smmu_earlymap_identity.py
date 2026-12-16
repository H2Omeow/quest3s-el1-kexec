#!/usr/bin/env python3
"""R73: DOMAIN_ATTR_EARLY_MAP=0 must not touch a bypass (identity) domain.

sde's _sde_kms_mmu_init clears early_map on every display domain. Under the
handoff the secure display CB (smmu_sde_sec_cb) keeps its adopted identity
default domain, which owns no context bank; arm_smmu_enable_s1_translations
then indexed cbs[] with an unset cbndx and oopsed in a kworker (r73z25 SDAM:
"arm_smmu_enable_s1_tran..." / "kworker/4:2 __arm_smmu_...").
usage: patch_smmu_earlymap_identity.py <arm-smmu.c>
"""
import sys

p = sys.argv[1]
s = open(p).read()
old = '''			if (smmu_domain->smmu)
				ret = arm_smmu_enable_s1_translations(
								smmu_domain);
'''
new = '''			/* R73: an identity/bypass domain has no context bank to enable */
			if (smmu_domain->smmu &&
			    smmu_domain->stage != ARM_SMMU_DOMAIN_BYPASS &&
			    domain->type != IOMMU_DOMAIN_IDENTITY)
				ret = arm_smmu_enable_s1_translations(
								smmu_domain);
'''
assert s.count(old) == 1 and 'R73: an identity/bypass domain' not in s
s = s.replace(old, new)
open(p, 'w').write(s)
print('patched', p)
