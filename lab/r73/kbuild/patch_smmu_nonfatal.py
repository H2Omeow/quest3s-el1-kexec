#!/usr/bin/env python3
"""R73: do not BUG() on a context fault that has no client fault handler.

r73z38 died in arm_smmu_context_fault (irq/124, the GPU SMMU 3da0000) while msm_kgsl was
being loaded: the GPU was still busy from stock (screen on at handoff) and faulted on a
context bank before kgsl registered its handler -> BUG_ON(!NON_FATAL_FAULTS). Print the
fault, terminate the transaction and carry on instead.

Param (arm_smmu): r73_fatal_faults (default 0 = never BUG on an unhandled context fault).
usage: patch_smmu_nonfatal.py <arm-smmu.c>
"""
import sys
p = sys.argv[1]
s = open(p).read()
assert 'r73_fatal_faults' not in s
old = '''		BUG_ON(!test_bit(DOMAIN_ATTR_NON_FATAL_FAULTS, smmu_domain->attributes));
	}
	if (ret != -EBUSY) {'''
new = '''		if (r73_fatal_faults)
			BUG_ON(!test_bit(DOMAIN_ATTR_NON_FATAL_FAULTS, smmu_domain->attributes));
		else if (!test_bit(DOMAIN_ATTR_NON_FATAL_FAULTS, smmu_domain->attributes))
			dev_err_ratelimited(smmu->dev,
				"R73_SMMU unhandled context fault cb=%d fsr=%#x: terminated, not fatal\\n",
				idx, fsr);
	}
	if (ret != -EBUSY) {'''
assert s.count(old) == 1
s = s.replace(old, new, 1)
old2 = 'static irqreturn_t arm_smmu_context_fault(int irq, void *dev)\n{'
assert s.count(old2) == 1
s = s.replace(old2, '''static bool r73_fatal_faults;
module_param_named(r73_fatal_faults, r73_fatal_faults, bool, 0644);

''' + old2, 1)
open(p, 'w').write(s)
print('patched', p)
