#!/usr/bin/env python3
"""R73z72: let the booted system give up votes that were only kept for the EL1 handoff.
Everything stays held by default; writing a comma list of device/resource names to the new
parameters releases exactly those (display, camera, video; never GCC/UFS/USB/CX/MX)."""
K='/var/tmp/quest-r73/r73src/'
def ed(f,pairs):
    s=open(K+f).read()
    for a,b in pairs:
        assert s.count(a)==1,(f,s.count(a),a[:60]); s=s.replace(a,b)
    open(K+f,'w').write(s)
MATCH='''/* token of the comma list @list that occurs in @name */
static bool r73_listed(const char *list, const char *name)
{
	char tok[48];
	size_t n;

	while (*list) {
		n = strcspn(list, ",\\n");
		if (n && n < sizeof(tok)) {
			memcpy(tok, list, n);
			tok[n] = 0;
			if (strstr(name, tok))
				return true;
		}
		list += n;
		if (*list)
			list++;
	}
	return false;
}

'''
ed('drivers/clk/qcom/common.c',[('''void qcom_cc_sync_state(struct device *dev, const struct qcom_cc_desc *desc)
{
	if (qcom_cc_handoff_keep_boot_clocks) {
''',MATCH+'''static struct r73_held_cc {
	struct device *dev;
	const struct qcom_cc_desc *desc;
} r73_held[16];
static DEFINE_MUTEX(r73_held_lock);

/* echo af00000,ade0000 > .../handoff_release : run the skipped sync_state of these controllers */
static int r73_release_set(const char *val, const struct kernel_param *kp)
{
	int i, n = 0;

	mutex_lock(&r73_held_lock);
	for (i = 0; i < ARRAY_SIZE(r73_held); i++) {
		struct device *dev = r73_held[i].dev;

		if (!dev || !r73_listed(val, dev_name(dev)))
			continue;
		r73_held[i].dev = NULL;
		dev_warn(dev, "R73_REL releasing boot clocks and voltage proxies\\n");
		clk_sync_state(dev);
		clk_vdd_proxy_unvote(dev, r73_held[i].desc);
		dev_warn(dev, "R73_REL released\\n");
		n++;
	}
	mutex_unlock(&r73_held_lock);
	return n ? 0 : -ENOENT;
}

static const struct kernel_param_ops r73_release_ops = { .set = r73_release_set };
module_param_cb(handoff_release, &r73_release_ops, NULL, 0200);

void qcom_cc_sync_state(struct device *dev, const struct qcom_cc_desc *desc)
{
	if (qcom_cc_handoff_keep_boot_clocks) {
		int i;

		mutex_lock(&r73_held_lock);
		for (i = 0; i < ARRAY_SIZE(r73_held); i++) {
			if (r73_held[i].dev)
				continue;
			r73_held[i].dev = dev;
			r73_held[i].desc = desc;
			break;
		}
		mutex_unlock(&r73_held_lock);
''')])
ed('drivers/regulator/proxy-consumer.c',[('''/* Number of proxy votes deliberately held forever because of handoff mode. */
static unsigned int proxy_consumers_retained;
''','''/* Number of proxy votes deliberately held because of handoff mode. */
static unsigned int proxy_consumers_retained;
static LIST_HEAD(r73_retained_list);
static bool r73_releasing;
'''),('''	if (regulator_in_handoff_mode()) {
		proxy_consumers_retained++;
''','''	if (regulator_in_handoff_mode() && !r73_releasing) {
		proxy_consumers_retained++;
'''),('''			consumer->current_uA, proxy_consumers_retained);
		list_del(&consumer->list);
		return 0;
''','''			consumer->current_uA, proxy_consumers_retained);
		list_move_tail(&consumer->list, &r73_retained_list);
		return 0;
'''),('''/**
 * regulator_proxy_consumer_unregister() - unregister the proxy consumers of a
''',MATCH+'''/* echo af09000,15709000 > .../handoff_release : drop the retained votes of these devices */
static int r73_release_set(const char *val, const struct kernel_param *kp)
{
	struct proxy_consumer *c, *t;
	int n = 0;

	mutex_lock(&proxy_consumer_list_lock);
	r73_releasing = true;
	list_for_each_entry_safe(c, t, &r73_retained_list, list) {
		if (!c->dev || !r73_listed(val, dev_name(c->dev)))
			continue;
		pr_warn("R73_REL proxy vote of %s released\\n", dev_name(c->dev));
		regulator_proxy_consumer_remove(c);
		n++;
	}
	r73_releasing = false;
	mutex_unlock(&proxy_consumer_list_lock);
	return n ? 0 : -ENOENT;
}

static const struct kernel_param_ops r73_release_ops = { .set = r73_release_set };
module_param_cb(handoff_release, &r73_release_ops, NULL, 0200);

/**
 * regulator_proxy_consumer_unregister() - unregister the proxy consumers of a
''')])
ed('drivers/regulator/rpmh-regulator.c',[('''#define R73_ARC_MAX 16
''','''/* ARC resources (exact names, comma list) that follow the real request, down as well as up. */
static char r73_lower[64];
module_param_string(handoff_lower, r73_lower, sizeof(r73_lower), 0644);

static bool r73_may_lower(const char *name)
{
	size_t n = strlen(name);
	const char *p = r73_lower;

	while (*p) {
		size_t k = strcspn(p, ",\\n");

		if (k == n && !strncmp(p, name, n))
			return true;
		p += k;
		if (*p)
			p++;
	}
	return false;
}

#define R73_ARC_MAX 16
'''),('''	int i, j = 0, rc;

	if (aggr_vreg->regulator_type == RPMH_REGULATOR_TYPE_ARC) {
''','''	int i, j = 0, rc;

	if (aggr_vreg->regulator_type == RPMH_REGULATOR_TYPE_ARC &&
	    r73_may_lower(aggr_vreg->resource_name)) {
		u32 lvl = (req->valid & BIT(RPMH_REGULATOR_REG_ARC_LEVEL)) ?
				req->reg[RPMH_REGULATOR_REG_ARC_LEVEL] : 0;

		if ((sent->valid & BIT(RPMH_REGULATOR_REG_ARC_LEVEL)) &&
		    sent->reg[RPMH_REGULATOR_REG_ARC_LEVEL] == lvl)
			return 0;
		cmd[0].addr = aggr_vreg->addr;
		cmd[0].data = lvl;
		cmd[0].wait = true;
		rc = r73_rpmh_write_live(aggr_vreg->dev, cmd, 1);
		if (!rc) {
			sent->reg[RPMH_REGULATOR_REG_ARC_LEVEL] = lvl;
			sent->valid |= BIT(RPMH_REGULATOR_REG_ARC_LEVEL);
		}
		return rc;
	}

	if (aggr_vreg->regulator_type == RPMH_REGULATOR_TYPE_ARC) {
'''),('''	if (regulator_in_handoff_mode() && r73_vote_allowed(aggr_vreg->resource_name))''','''	if (regulator_in_handoff_mode() &&
	    (r73_vote_allowed(aggr_vreg->resource_name) ||
	     (aggr_vreg->regulator_type == RPMH_REGULATOR_TYPE_ARC &&
	      r73_may_lower(aggr_vreg->resource_name))))''')])
