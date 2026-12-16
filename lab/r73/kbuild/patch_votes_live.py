#!/usr/bin/env python3
"""R73z61: make the allowed votes really reach the hardware.

The device boots with qcom_rpmh.handoff_skip_votes=1, which makes every rpmh_write*()
return 0 without sending anything, so z58..z60 never changed a rail. That flag lives in
the Image; rpmh-regulator finds it via kallsyms (kprobe lookup) and clears it only while
an allowed vote is being sent. bcm-voter uses the same exported bracket for MM0."""
B = '/var/tmp/quest-r73/r73src/drivers/'
def sub(f, *prs):
    s = open(B + f).read()
    for o, n in prs:
        assert s.count(o) == 1, (f, s.count(o), o[:80]); s = s.replace(o, n)
    open(B + f, 'w').write(s); print('patched', f)
sub('regulator/rpmh-regulator.c',
 ('static char *r73_allow = ', '''static bool *r73_skip_flag;
static DEFINE_MUTEX(r73_live_lock);

static __nocfi bool *r73_find_skip_flag(void)
{
	struct kprobe kp = { .symbol_name = "kallsyms_lookup_name" };
	unsigned long (*lookup)(const char *name);

	if (register_kprobe(&kp) < 0)
		return ERR_PTR(-ENOENT);
	lookup = (void *)kp.addr;
	unregister_kprobe(&kp);
	return (bool *)lookup("rpmh_handoff_skip_votes") ?: ERR_PTR(-ENOENT);
}

/* Bracket a vote that must reach the hardware although qcom_rpmh skips votes. */
void r73_votes_live_begin(bool *was)
{
	mutex_lock(&r73_live_lock);
	if (!r73_skip_flag) {
		r73_skip_flag = r73_find_skip_flag();
		pr_warn("R73_RPMH skip flag lookup %s, value=%d\\n",
			IS_ERR(r73_skip_flag) ? "failed" : "ok",
			IS_ERR(r73_skip_flag) ? -1 : *r73_skip_flag);
	}
	*was = false;
	if (!IS_ERR(r73_skip_flag)) {
		*was = READ_ONCE(*r73_skip_flag);
		WRITE_ONCE(*r73_skip_flag, false);
	}
}
EXPORT_SYMBOL_GPL(r73_votes_live_begin);

void r73_votes_live_end(bool was)
{
	if (!IS_ERR(r73_skip_flag))
		WRITE_ONCE(*r73_skip_flag, was);
	mutex_unlock(&r73_live_lock);
}
EXPORT_SYMBOL_GPL(r73_votes_live_end);

static int r73_rpmh_write_live(const struct device *dev, const struct tcs_cmd *cmd, u32 n)
{
	ktime_t t0;
	bool was;
	int rc;

	r73_votes_live_begin(&was);
	t0 = ktime_get();
	rc = rpmh_write(dev, RPMH_ACTIVE_ONLY_STATE, cmd, n);
	pr_warn("R73_RPMH live write addr=%#x data=%#x n=%u rc=%d took=%lldus\\n",
		cmd[0].addr, cmd[0].data, n, rc, ktime_us_delta(ktime_get(), t0));
	r73_votes_live_end(was);
	return rc;
}

static char *r73_allow = '''),
 ('rc = rpmh_write(a->dev, RPMH_ACTIVE_ONLY_STATE, &cmd, 1);', 'rc = r73_rpmh_write_live(a->dev, &cmd, 1);'),
 ('	rc = rpmh_write(aggr_vreg->dev, RPMH_ACTIVE_ONLY_STATE, cmd, j);\n	pr_warn("R73_RPMH %s sent',
  '	rc = r73_rpmh_write_live(aggr_vreg->dev, cmd, j);\n	pr_warn("R73_RPMH %s sent'),
 ('#include <linux/kernel.h>\n', '#include <linux/kernel.h>\n#include <linux/kprobes.h>\n#include <linux/ktime.h>\n'))
sub('interconnect/qcom/bcm-voter.c',
 ('static char *bcm_handoff_allow = ', '''void r73_votes_live_begin(bool *was);
void r73_votes_live_end(bool was);

static char *bcm_handoff_allow = '''),
 ('''		ret = rpmh_write_batch(voter->dev, RPMH_ACTIVE_ONLY_STATE, cmds, commit_idx);
		pr_warn_ratelimited(''', '''		{
			static u32 last;
			bool was;

			if (cmds[0].data == last)	/* unchanged: already live */
				goto out;
			last = cmds[0].data;
			r73_votes_live_begin(&was);
			ret = rpmh_write_batch(voter->dev, RPMH_ACTIVE_ONLY_STATE, cmds, commit_idx);
			r73_votes_live_end(was);
		}
		pr_warn_ratelimited('''))
