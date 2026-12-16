#!/usr/bin/env python3
"""R73z60: PLL0 is handed over locked at 600 MHz and only starts losing lock after R73
raises it to 1650 MHz (z59). At dispcc probe, sweep PLL rate against mx/cx/mmcx level,
keep the first level where 1650 MHz holds lock, else cap the MDP clock to the highest
rate that does. rpmh-regulator exports r73_rpmh_raise() (raise-only, ARC only)."""
B = '/var/tmp/quest-r73/r73src/drivers/'
def sub(f, *prs):
    s = open(B + f).read()
    for o, n in prs:
        assert s.count(o) == 1, (f, s.count(o), o[:80]); s = s.replace(o, n)
    open(B + f, 'w').write(s); print('patched', f)
sub('regulator/rpmh-regulator.c',
 ('/* Raise-only, active set only. aggr_req_active records what was really sent. */\n',
  '''#define R73_ARC_MAX 16
static struct rpmh_aggr_vreg *r73_arcs[R73_ARC_MAX];

static void r73_note_arc(struct rpmh_aggr_vreg *a)
{
	int i;

	if (a->regulator_type != RPMH_REGULATOR_TYPE_ARC)
		return;
	for (i = 0; i < R73_ARC_MAX; i++)
		if (r73_arcs[i] == a || (!r73_arcs[i] && !cmpxchg(&r73_arcs[i], NULL, a)))
			return;
}

/* Send one ARC level for a resource, never below what this kernel already sent. */
int r73_rpmh_raise(const char *name, u32 level)
{
	struct rpmh_regulator_request *sent;
	struct rpmh_aggr_vreg *a = NULL;
	struct tcs_cmd cmd = { 0 };
	int i, rc = 0;

	for (i = 0; i < R73_ARC_MAX && r73_arcs[i]; i++)
		if (!strcmp(r73_arcs[i]->resource_name, name))
			a = r73_arcs[i];
	if (!a)
		return -ENODEV;
	mutex_lock(&a->lock);
	sent = &a->aggr_req_active;
	for (i = 0; i < a->level_count - 1 && a->level[i] < level; i++)
		;
	if (!(sent->valid & BIT(RPMH_REGULATOR_REG_ARC_LEVEL)) ||
	    sent->reg[RPMH_REGULATOR_REG_ARC_LEVEL] < i) {
		cmd.addr = a->addr;
		cmd.data = i;
		cmd.wait = true;
		rc = rpmh_write(a->dev, RPMH_ACTIVE_ONLY_STATE, &cmd, 1);
		if (!rc) {
			sent->reg[RPMH_REGULATOR_REG_ARC_LEVEL] = i;
			sent->valid |= BIT(RPMH_REGULATOR_REG_ARC_LEVEL);
		}
		pr_warn("R73_RPMH raise %s idx=%d level=%u rc=%d\\n", name, i, a->level[i], rc);
	}
	mutex_unlock(&a->lock);
	return rc;
}
EXPORT_SYMBOL_GPL(r73_rpmh_raise);

/* Raise-only, active set only. aggr_req_active records what was really sent. */
'''),
 ('	if (regulator_in_handoff_mode() && r73_vote_allowed(',
  '	if (regulator_in_handoff_mode())\n		r73_note_arc(aggr_vreg);\n	if (regulator_in_handoff_mode() && r73_vote_allowed('))
sub('clk/qcom/dispcc0-anorak.c',
 ('static int disp_cc_0_anorak_probe(', '''int r73_rpmh_raise(const char *name, u32 level);

static const struct freq_tbl r73_mdp_tbl_500[] = {
	F(200000000, P_MDSS_0_DISP_CC_PLL0_OUT_MAIN, 3, 0, 0),
	F(325000000, P_MDSS_0_DISP_CC_PLL0_OUT_MAIN, 3, 0, 0),
	F(375000000, P_MDSS_0_DISP_CC_PLL0_OUT_MAIN, 3, 0, 0),
	F(500000000, P_MDSS_0_DISP_CC_PLL0_OUT_MAIN, 3, 0, 0),
	{ }
};
static const struct freq_tbl r73_mdp_tbl_375[] = {
	F(200000000, P_MDSS_0_DISP_CC_PLL0_OUT_MAIN, 3, 0, 0),
	F(325000000, P_MDSS_0_DISP_CC_PLL0_OUT_MAIN, 3, 0, 0),
	F(375000000, P_MDSS_0_DISP_CC_PLL0_OUT_MAIN, 3, 0, 0),
	{ }
};
static const struct freq_tbl r73_mdp_tbl_200[] = {
	F(200000000, P_MDSS_0_DISP_CC_PLL0_OUT_MAIN, 3, 0, 0),
	{ }
};

static void r73_pll0_sweep(struct regmap *m)
{
	static const u32 mhz[] = { 600, 975, 1125, 1500, 1650 };
	static const struct { const char *tag; u32 mx, mm; } st[] = {
		{ "inherited", 0, 0 }, { "mx256", 256, 256 }, { "mx384", 384, 256 },
		{ "all384", 384, 384 }, { "all416", 416, 416 } };
	struct clk *c = mdss_0_disp_cc_pll0.clkr.hw.clk;
	u32 bad[ARRAY_SIZE(mhz)], s, r, i;
	int rc;

	if (IS_ERR_OR_NULL(c))
		return;
	clk_set_rate(c, 600000000);
	rc = clk_prepare_enable(c);
	if (rc) {
		pr_err("R73_PLL0 sweep enable rc=%d\\n", rc);
		return;
	}
	for (s = 0; s < ARRAY_SIZE(st); s++) {
		if (st[s].mx) {
			r73_rpmh_raise("mx.lvl", st[s].mx);
			r73_rpmh_raise("cx.lvl", st[s].mm);
			r73_rpmh_raise("mmcx.lvl", st[s].mm);
			udelay(200);
		}
		for (r = 0; r < ARRAY_SIZE(mhz); r++) {
			rc = clk_set_rate(c, mhz[r] * 1000000UL);
			udelay(100);
			for (i = 0, bad[r] = 0; i < 1000; i++) {
				bad[r] += !(r73_cc(m, 0x0) & BIT(31));
				udelay(5);
			}
			if (rc)
				pr_warn("R73_PLL0 sweep set %u rc=%d\\n", mhz[r], rc);
		}
		pr_warn("R73_PLL0 sweep %s unlocked/1000: 600=%u 975=%u 1125=%u 1500=%u 1650=%u l=%#x a=%#x\\n",
			st[s].tag, bad[0], bad[1], bad[2], bad[3], bad[4],
			r73_cc(m, 0x10), r73_cc(m, 0x14));
		if (!bad[3] && !bad[4])
			break;
	}
	if (bad[4])
		mdss_0_disp_cc_mdss_mdp_clk_src.freq_tbl = !bad[3] ? r73_mdp_tbl_500 :
			!bad[2] ? r73_mdp_tbl_375 : r73_mdp_tbl_200;
	pr_warn("R73_PLL0 sweep done, mdp max=%u MHz\\n",
		!bad[4] ? 550 : !bad[3] ? 500 : !bad[2] ? 375 : 200);
	clk_set_rate(c, 600000000);
	clk_disable_unprepare(c);
}

static int disp_cc_0_anorak_probe('''),
 ('	pm_runtime_put_sync(&pdev->dev);\n	dev_info(&pdev->dev, "Registered DISP CC 0',
  '	r73_pll0_sweep(regmap);\n	pm_runtime_put_sync(&pdev->dev);\n	dev_info(&pdev->dev, "Registered DISP CC 0'))
