#!/usr/bin/env python3
"""R73z49: log every adopted apps-smmu stream mapping and, with
handoff_fault_stale=1, block adopted streams that still translate through the
previous kernel's page tables (S2CR -> FAULT) unless R73 later claims them.

Why: an adopted TRANS S2CR keeps pointing at stock's context bank whose page
tables live in memory R73 has reclaimed. A master still doing DMA there either
faults or writes into random R73 pages. Blocking turns silent corruption into
global faults that name the stream ID (GFSYNR1).

Masters R73 claims later (takeover / reuse / normal attach) get their S2CR
rewritten to TRANS by arm_smmu_domain_add_master, because the software type is
set to FAULT while cbndx/cb_handoff are kept. Identity-adopted masters stay
blocked. SIDs in handoff_s1_bypass_sids / handoff_bypass_sids /
handoff_keep_sids, and banks whose stock SCTLR.M is 0, are left alone.
"""
import sys

path = sys.argv[1]
s = open(path).read()
if 'handoff_fault_stale' in s:
    print('already patched')
    sys.exit(0)

anchor = 'static int arm_smmu_handoff_cbs(struct arm_smmu_device *smmu)\n{'
assert s.count(anchor) == 1
helper = r'''/* R73z49: see kbuild/patch_smmu_fault_stale.py */
static bool handoff_fault_stale;
module_param(handoff_fault_stale, bool, 0444);
MODULE_PARM_DESC(handoff_fault_stale, "Kernel handoff only: set adopted translating S2CRs to FAULT until this kernel claims them.");
static char *handoff_fault_stale_smmu = "apps-smmu";
module_param(handoff_fault_stale_smmu, charp, 0444);
static unsigned int handoff_keep_sids[16];
static unsigned int handoff_nr_keep_sids;
module_param_array(handoff_keep_sids, uint, &handoff_nr_keep_sids, 0444);
static int handoff_faulted_cnt;
module_param(handoff_faulted_cnt, int, 0444);

static bool arm_smmu_handoff_sid_in(const unsigned int *l, unsigned int n, u16 id)
{
	unsigned int k;

	for (k = 0; k < n; k++)
		if (l[k] == id)
			return true;
	return false;
}

static void arm_smmu_handoff_stale_one(struct arm_smmu_device *smmu, u32 i)
{
	struct arm_smmu_s2cr *s2cr = &smmu->s2crs[i];
	u16 id = smmu->smrs[i].id, mask = smmu->smrs[i].mask;
	const char *why = "logged";
	bool fault = false;

	if (s2cr->type == S2CR_TYPE_TRANS) {
		int cb = s2cr->cbndx;
		u32 sctlr = arm_smmu_cb_read(smmu, cb, ARM_SMMU_CB_SCTLR);
		u32 fsr = arm_smmu_cb_read(smmu, cb, ARM_SMMU_CB_FSR);
		u64 far = arm_smmu_cb_readq(smmu, cb, ARM_SMMU_CB_FAR);
		u64 ttbr0 = arm_smmu_cb_readq(smmu, cb, ARM_SMMU_CB_TTBR0);

		if (handoff_fault_stale && handoff_fault_stale_smmu &&
		    strstr(dev_name(smmu->dev), handoff_fault_stale_smmu)) {
			if (arm_smmu_handoff_sid_in(handoff_s1_bypass_sids, handoff_nr_s1_bypass_sids, id) ||
			    arm_smmu_handoff_sid_in(handoff_bypass_sids, handoff_nr_bypass_sids, id) ||
			    arm_smmu_handoff_sid_in(handoff_keep_sids, handoff_nr_keep_sids, id)) {
				why = "kept";
			} else if (!(sctlr & ARM_SMMU_SCTLR_M)) {
				why = "kept-s1off";
			} else {
				why = "FAULTED";
				fault = true;
			}
		}
		dev_info(smmu->dev,
			 "handoff: stale idx %u sid 0x%x mask 0x%x cb %d sctlr 0x%x fsr 0x%x far 0x%llx ttbr0 0x%llx %s\n",
			 i, id, mask, cb, sctlr, fsr, far, ttbr0, why);
	} else {
		dev_info(smmu->dev, "handoff: adopted idx %u sid 0x%x mask 0x%x type %d\n",
			 i, id, mask, s2cr->type);
	}

	if (fault) {
		u32 reg = FIELD_PREP(ARM_SMMU_S2CR_TYPE, S2CR_TYPE_FAULT);

		if (smmu->features & ARM_SMMU_FEAT_EXIDS)
			reg |= ARM_SMMU_S2CR_EXIDVALID;
		arm_smmu_gr0_write(smmu, ARM_SMMU_GR0_S2CR(i), reg);
		s2cr->type = S2CR_TYPE_FAULT;
		handoff_faulted_cnt++;
	}
}

'''
s = s.replace(anchor, helper + anchor)

old = '''			adopted++;
			if (smmu->s2crs[i].cb_handoff) {
				if (!test_bit(smmu->s2crs[i].cbndx, smmu->context_map))
					kept_cbs++;
				bitmap_set(smmu->context_map, smmu->s2crs[i].cbndx, 1);
			}
'''
assert s.count(old) == 1
new = old + '''			arm_smmu_handoff_stale_one(smmu, i);
'''
s = s.replace(old, new)

old2 = '''			 "handoff: adopted %d live stream mappings, %d context banks left untouched\\n",
			 adopted, kept_cbs);'''
assert s.count(old2) == 1
new2 = old2 + '''
		if (handoff_faulted_cnt)
			dev_info(smmu->dev, "handoff: %d stale translating streams set to FAULT\\n",
				 handoff_faulted_cnt);'''
s = s.replace(old2, new2)
open(path, 'w').write(s)
print('patched')
