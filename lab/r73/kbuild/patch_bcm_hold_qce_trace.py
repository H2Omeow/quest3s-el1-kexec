#!/usr/bin/env python3
# R73: 交接后 BCM 投票"只升不降"(handoff_hold) + BCM/qcedev 跟踪。
# 背景:R73 的 apps DRV 对某 BCM 的新投票会覆盖 stock 遗留的投票，而 UFS/USB 等沿用
# stock 状态、没在 R73 里重新投票;qcedev 投高再投 0 时，共用 BCM 可能被压到 0 → 总线断。
# 用法: patch_bcm_hold_qce_trace.py <r73src>
import sys, pathlib
src = pathlib.Path(sys.argv[1])

def patch(path, pairs):
    p = src / path
    s = p.read_text()
    for old, new in pairs:
        assert s.count(old) == 1, (path, old[:60])
        s = s.replace(old, new, 1)
    p.write_text(s)
    print('patched', p)

bcm_helpers = r'''static LIST_HEAD(bcm_voters);
static DEFINE_MUTEX(bcm_voter_lock);

/*
 * R73 EL1 handoff: the previous kernel's votes are still live in the apps DRV,
 * and several bus masters (UFS, USB, ...) keep running on them without having
 * voted again in this kernel. A new apps vote for a BCM replaces the inherited
 * one, so never send a value below the highest value this kernel has sent for
 * that BCM (per bucket) while handoff_hold is set.
 */
static bool bcm_handoff_hold = true;
module_param_named(handoff_hold, bcm_handoff_hold, bool, 0644);
MODULE_PARM_DESC(handoff_hold, "Never lower a BCM vote after an EL1 handoff");
static int bcm_handoff_trace = 400;
module_param_named(handoff_trace, bcm_handoff_trace, int, 0644);
MODULE_PARM_DESC(handoff_trace, "Number of R73_BCM trace lines left");
static unsigned int bcm_handoff_held;
module_param_named(handoff_held, bcm_handoff_held, uint, 0444);

#define R73_BCM_SLOTS 256
struct r73_bcm_floor {
	const struct qcom_icc_bcm *bcm;
	u64 x[QCOM_ICC_NUM_BUCKETS];
	u64 y[QCOM_ICC_NUM_BUCKETS];
};
static struct r73_bcm_floor r73_bcm_floors[R73_BCM_SLOTS];
static DEFINE_SPINLOCK(r73_bcm_floor_lock);

/* Returns true when a vote was raised to the floor. */
static bool r73_bcm_hold(struct qcom_icc_bcm *bcm)
{
	struct r73_bcm_floor *f = NULL;
	bool held = false;
	unsigned long flags;
	int i, b;

	spin_lock_irqsave(&r73_bcm_floor_lock, flags);
	for (i = 0; i < R73_BCM_SLOTS; i++) {
		if (r73_bcm_floors[i].bcm == bcm || !r73_bcm_floors[i].bcm) {
			f = &r73_bcm_floors[i];
			break;
		}
	}
	if (f) {
		f->bcm = bcm;
		for (b = 0; b < QCOM_ICC_NUM_BUCKETS; b++) {
			if (bcm_handoff_hold) {
				if (bcm->vote_x[b] < f->x[b]) {
					bcm->vote_x[b] = f->x[b];
					held = true;
				}
				if (bcm->vote_y[b] < f->y[b]) {
					bcm->vote_y[b] = f->y[b];
					held = true;
				}
			}
			f->x[b] = max(f->x[b], bcm->vote_x[b]);
			f->y[b] = max(f->y[b], bcm->vote_y[b]);
		}
	}
	if (held)
		bcm_handoff_held++;
	spin_unlock_irqrestore(&r73_bcm_floor_lock, flags);
	return held;
}
'''

patch('drivers/interconnect/qcom/bcm-voter.c', [
    ('static LIST_HEAD(bcm_voters);\nstatic DEFINE_MUTEX(bcm_voter_lock);\n', bcm_helpers),
    ('''	list_for_each_entry(bcm, &voter->commit_list, list)
		bcm_aggregate(bcm, voter->init);
''', '''	list_for_each_entry(bcm, &voter->commit_list, list) {
		bool held;

		bcm_aggregate(bcm, voter->init);
		held = r73_bcm_hold(bcm);
		if (bcm_handoff_trace > 0) {
			bcm_handoff_trace--;
			pr_warn("R73_BCM %s amc x=%llu y=%llu init=%d%s\\n", bcm->name,
				bcm->vote_x[QCOM_ICC_BUCKET_AMC],
				bcm->vote_y[QCOM_ICC_BUCKET_AMC], voter->init,
				held ? " HELD" : "");
		}
	}
'''),
    ('''	if (ret && ret != -EBUSY) {
		pr_err("Error sending AMC RPMH requests (%d)\\n", ret);''',
     '''	if (ret && bcm_handoff_trace > 0)
		pr_warn("R73_BCM amc ret=%d\\n", ret);
	if (ret && ret != -EBUSY) {
		pr_err("Error sending AMC RPMH requests (%d)\\n", ret);'''),
])

qce_step = r'''
/* R73: trace qcedev probe steps after an EL1 handoff (dev_warn + flush time). */
static int qcedev_handoff_trace_ms = 300;
module_param_named(handoff_trace_ms, qcedev_handoff_trace_ms, int, 0644);
#define r73_qce_step(fmt, ...)						\
	do {								\
		if (qcedev_handoff_trace_ms >= 0) {			\
			pr_warn("R73_QCE " fmt "\n", ##__VA_ARGS__);	\
			if (qcedev_handoff_trace_ms > 0)		\
				msleep(qcedev_handoff_trace_ms);	\
		}							\
	} while (0)

static int qcedev_probe_device(struct platform_device *pdev)
{'''

patch('drivers/crypto/msm/qcedev.c', [
    ('static int qcedev_probe_device(struct platform_device *pdev)\n{', qce_step),
    ('''	rc = icc_set_bw(podev->icc_path, podev->icc_avg_bw,
				podev->icc_peak_bw);
	if (rc) {
		pr_err("%s Unable to set high bandwidth\\n", __func__);
		goto exit_unregister_bus_scale;
	}

	handle = qce_open(pdev, &rc);
	if (handle == NULL) {''', '''	r73_qce_step("vote high avg=%u peak=%u", podev->icc_avg_bw, podev->icc_peak_bw);
	rc = icc_set_bw(podev->icc_path, podev->icc_avg_bw,
				podev->icc_peak_bw);
	r73_qce_step("vote high rc=%d", rc);
	if (rc) {
		pr_err("%s Unable to set high bandwidth\\n", __func__);
		goto exit_unregister_bus_scale;
	}

	handle = qce_open(pdev, &rc);
	r73_qce_step("qce_open handle=%d rc=%d", handle != NULL, rc);
	if (handle == NULL) {'''),
    ('''	rc = icc_set_bw(podev->icc_path, 0, 0);
	if (rc) {
		pr_err("%s Unable to set to low bandwidth\\n", __func__);
		goto exit_qce_close;
	}
''', '''	r73_qce_step("irqs off, vote low");
	rc = icc_set_bw(podev->icc_path, 0, 0);
	r73_qce_step("vote low rc=%d", rc);
	if (rc) {
		pr_err("%s Unable to set to low bandwidth\\n", __func__);
		goto exit_qce_close;
	}
'''),
])

p = src / 'drivers/crypto/msm/qcedev.c'
s = p.read_text()
if '#include <linux/delay.h>' not in s:
    s = s.replace('#include <linux/module.h>', '#include <linux/module.h>\n#include <linux/delay.h>', 1)
    assert '#include <linux/delay.h>' in s
    p.write_text(s)
print('ok')
