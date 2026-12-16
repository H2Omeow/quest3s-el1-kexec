#!/usr/bin/env python3
"""R73z58: send the display's own RPMh votes after a screen-off handoff.

In handoff mode no regulator or BCM vote is sent, so the display runs on what stock left
with the screen off: mmcx.lvl off, ldob5 (panel 1.8 V) off, MM0 bandwidth 0. PLL0 then
loses lock ~17% of the time and MDP register accesses hang the SoC (z42, z55..z57).
rpmh-regulator: resources named in handoff_allow are sent, raise-only, active set only;
  an ARC resource gets exactly handoff_arc_level (256 = NOM, what stock uses screen-on,
  with cx/mx also at 256 in both states).
bcm-voter: with handoff_novote, BCMs named in handoff_allow are still sent by the apps
  voter (active set only; handoff_hold keeps them from dropping)."""
B = '/var/tmp/quest-r73/r73src/drivers/'
def sub(f, *prs):
    s = open(B + f).read(); assert 'handoff_allow' not in s, f
    for o, n in prs:
        assert s.count(o) == 1, (f, s.count(o), o[:80]); s = s.replace(o, n)
    open(B + f, 'w').write(s); print('patched', f)
sub('regulator/rpmh-regulator.c',
 ('/**\n * rpmh_regulator_send_aggregate_requests() - aggregate the requests from all\n',
  '''static char *r73_allow = "mmcx.lvl,ldob5";
module_param_named(handoff_allow, r73_allow, charp, 0444);
MODULE_PARM_DESC(handoff_allow, "RPMh resources whose votes are sent (raise-only) in handoff mode");
static unsigned int r73_arc_level = 256;
module_param_named(handoff_arc_level, r73_arc_level, uint, 0444);
MODULE_PARM_DESC(handoff_arc_level, "Level sent for allowed ARC resources");

static bool r73_vote_allowed(const char *name)
{
	const char *p = r73_allow;
	size_t n = strlen(name);

	while (p && *p) {
		if (!strncmp(p, name, n) && (p[n] == ',' || !p[n]))
			return true;
		p = strchr(p, ',');
		if (p)
			p++;
	}
	return false;
}

/* Raise-only, active set only. aggr_req_active records what was really sent. */
static int r73_send_allowed(struct rpmh_aggr_vreg *aggr_vreg,
			    struct rpmh_regulator_request *req, int max_reg_index)
{
	struct tcs_cmd cmd[RPMH_REGULATOR_REG_MAX] = { {0} };
	struct rpmh_regulator_request *sent = &aggr_vreg->aggr_req_active;
	int i, j = 0, rc;

	if (aggr_vreg->regulator_type == RPMH_REGULATOR_TYPE_ARC) {
		if (!(req->valid & BIT(RPMH_REGULATOR_REG_ARC_LEVEL)) ||
		    !req->reg[RPMH_REGULATOR_REG_ARC_LEVEL])
			return 0;
		for (i = 0; i < aggr_vreg->level_count; i++)
			if (aggr_vreg->level[i] >= r73_arc_level)
				break;
		if (i == aggr_vreg->level_count)
			return 0;
		req->reg[RPMH_REGULATOR_REG_ARC_LEVEL] = i;
		req->valid = BIT(RPMH_REGULATOR_REG_ARC_LEVEL);
	} else if (aggr_vreg->regulator_type == RPMH_REGULATOR_TYPE_VRM) {
		/* nothing is sent until the rail is wanted on with a known voltage */
		if (!(req->valid & BIT(RPMH_REGULATOR_REG_VRM_ENABLE)) ||
		    !req->reg[RPMH_REGULATOR_REG_VRM_ENABLE] ||
		    !(req->valid & BIT(RPMH_REGULATOR_REG_VRM_VOLTAGE)) ||
		    !req->reg[RPMH_REGULATOR_REG_VRM_VOLTAGE])
			return 0;
	} else {
		return 0;
	}

	for (i = 0; i < max_reg_index; i++) {
		if (!(req->valid & BIT(i)))
			continue;
		if ((sent->valid & BIT(i)) && req->reg[i] <= sent->reg[i])
			continue;
		cmd[j].addr = aggr_vreg->addr + i * 4;
		cmd[j].data = req->reg[i];
		cmd[j].wait = true;
		j++;
	}
	if (!j)
		return 0;
	rpmh_regulator_reorder_cmds(aggr_vreg, cmd, j);
	rc = rpmh_write(aggr_vreg->dev, RPMH_ACTIVE_ONLY_STATE, cmd, j);
	pr_warn("R73_RPMH %s sent n=%d data=%#x/%#x/%#x rc=%d\\n", aggr_vreg->resource_name,
		j, cmd[0].data, cmd[1].data, cmd[2].data, rc);
	if (rc)
		return rc;
	for (i = 0; i < max_reg_index; i++) {
		if (!(req->valid & BIT(i)))
			continue;
		sent->reg[i] = (sent->valid & BIT(i)) ? max(sent->reg[i], req->reg[i]) : req->reg[i];
		sent->valid |= BIT(i);
	}
	return 0;
}

/**
 * rpmh_regulator_send_aggregate_requests() - aggregate the requests from all
'''),
 ('	if (regulator_in_handoff_mode()) {\n		atomic_inc(',
  '''	if (regulator_in_handoff_mode() && r73_vote_allowed(aggr_vreg->resource_name))
		return r73_send_allowed(aggr_vreg, &req_active, max_reg_index);
	if (regulator_in_handoff_mode()) {
		atomic_inc('''))
sub('interconnect/qcom/bcm-voter.c',
 ('#define R73_BCM_SLOTS 256\n', '''static char *bcm_handoff_allow = "MM0";
module_param_named(handoff_allow, bcm_handoff_allow, charp, 0444);
MODULE_PARM_DESC(handoff_allow, "BCMs the apps voter still sends while handoff_novote is set");

static bool r73_bcm_allowed(struct device *dev, const char *name)
{
	const char *p = bcm_handoff_allow;
	size_t n = strlen(name);

	/* the display RSC is a separate DRV whose registers may be unpowered */
	if (!strstr(dev_name(dev->parent), "17a00000"))
		return false;
	while (p && *p) {
		if (!strncmp(p, name, n) && (p[n] == ',' || !p[n]))
			return true;
		p = strchr(p, ',');
		if (p)
			p++;
	}
	return false;
}

#define R73_BCM_SLOTS 256
'''),
 ('''			pr_warn("R73_BCM handoff_novote: keeping inherited BCM votes\\n");
		goto out;
	}
''', '''			pr_warn("R73_BCM handoff_novote: keeping inherited BCM votes\\n");
		list_for_each_entry_safe(bcm, bcm_tmp, &voter->commit_list, list)
			if (!r73_bcm_allowed(voter->dev, bcm->name))
				list_del_init(&bcm->list);
		if (list_empty(&voter->commit_list))
			goto out;
		tcs_list_gen(voter, QCOM_ICC_BUCKET_AMC, cmds, commit_idx);
		if (!commit_idx[0])
			goto out;
		ret = rpmh_write_batch(voter->dev, RPMH_ACTIVE_ONLY_STATE, cmds, commit_idx);
		pr_warn_ratelimited("R73_BCM sent data=%#x ret=%d\\n", cmds[0].data, ret);
		goto out;
	}
'''))
