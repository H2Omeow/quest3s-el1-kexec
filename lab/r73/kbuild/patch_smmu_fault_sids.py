# R73z52: handoff_fault_sids[] - when given, handoff_fault_stale faults only these adopted stream IDs
p='/var/tmp/quest-r73/r73src/drivers/iommu/arm/arm-smmu/arm-smmu.c'
s=open(p).read()
assert 'handoff_fault_sids' not in s
o='static int handoff_faulted_cnt;\n'; assert s.count(o)==1
s=s.replace(o,'''static unsigned int handoff_fault_sids[32];
static unsigned int handoff_nr_fault_sids;
module_param_array(handoff_fault_sids, uint, &handoff_nr_fault_sids, 0444);
MODULE_PARM_DESC(handoff_fault_sids, "Kernel handoff only: if set, handoff_fault_stale faults only these adopted stream IDs.");
'''+o)
o='''				why = "kept";
			} else if (!(sctlr & ARM_SMMU_SCTLR_M)) {'''; assert s.count(o)==1
s=s.replace(o,'''				why = "kept";
			} else if (handoff_nr_fault_sids &&
				   !arm_smmu_handoff_sid_in(handoff_fault_sids, handoff_nr_fault_sids, id)) {
				why = "unlisted";
			} else if (!(sctlr & ARM_SMMU_SCTLR_M)) {''')
open(p,'w').write(s)
