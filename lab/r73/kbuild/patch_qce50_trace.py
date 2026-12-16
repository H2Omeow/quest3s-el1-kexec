#!/usr/bin/env python3
# R73: 在 qce50 的 qce_open / qce_sps_init 中逐步打点(R73_QCE50 + msleep),定位交接后加载 qcedev 的硬卡死点。
# 用法: patch_qce50_trace.py <r73src>
import sys, pathlib
p = pathlib.Path(sys.argv[1]) / 'drivers/crypto/msm/qce50.c'
s = p.read_text()

def rep(old, new):
    global s
    assert s.count(old) == 1, old[:70]
    s = s.replace(old, new, 1)

macro = r'''
/* R73 handoff trace: pr_warn + time for the ACM stream to drain before risky steps. */
static int qce50_handoff_trace_ms = 300;
module_param_named(handoff_trace_ms, qce50_handoff_trace_ms, int, 0644);
#define r73_qce50_step(fmt, ...)					\
	do {								\
		if (qce50_handoff_trace_ms >= 0) {			\
			pr_warn("R73_QCE50 " fmt "\n", ##__VA_ARGS__);	\
			if (qce50_handoff_trace_ms > 0)			\
				msleep(qce50_handoff_trace_ms);		\
		}							\
	} while (0)

static int _probe_ce_engine(struct qce_device *pce_dev)
{'''
rep('static int _probe_ce_engine(struct qce_device *pce_dev)\n{', macro)

rep('''	rev = readl_relaxed(pce_dev->iobase + CRYPTO_VERSION_REG);
''', '''	r73_qce50_step("read CRYPTO_VERSION phys=0x%x", pce_dev->phy_iobase);
	rev = readl_relaxed(pce_dev->iobase + CRYPTO_VERSION_REG);
	r73_qce50_step("CRYPTO_VERSION=0x%08x", rev);
''')

rep('''	rc = qce_sps_get_bam(pce_dev);
	if (rc)
		return rc;
''', '''	r73_qce50_step("sps get bam");
	rc = qce_sps_get_bam(pce_dev);
	r73_qce50_step("sps get bam rc=%d", rc);
	if (rc)
		return rc;
''')

rep('''		rc = qce_sps_init_ep_conn(pce_dev,
			&pce_dev->ce_bam_info.producer[i], i, true);
		if (rc)
			goto sps_connect_producer_err;
		rc = qce_sps_init_ep_conn(pce_dev,
			&pce_dev->ce_bam_info.consumer[i], i, false);
		if (rc)
			goto sps_connect_consumer_err;
''', '''		r73_qce50_step("ep producer op=%d", i);
		rc = qce_sps_init_ep_conn(pce_dev,
			&pce_dev->ce_bam_info.producer[i], i, true);
		if (rc)
			goto sps_connect_producer_err;
		r73_qce50_step("ep consumer op=%d", i);
		rc = qce_sps_init_ep_conn(pce_dev,
			&pce_dev->ce_bam_info.consumer[i], i, false);
		if (rc)
			goto sps_connect_consumer_err;
''')

rep('''	if (pce_dev->enable_s1_smmu) {
		if (qce_smmu_init(pce_dev)) {''', '''	r73_qce50_step("dt ok s1_smmu=%d no_clk=%d", pce_dev->enable_s1_smmu,
		       pce_dev->support_only_core_src_clk);
	if (pce_dev->enable_s1_smmu) {
		if (qce_smmu_init(pce_dev)) {''')

rep('''	*rc = __qce_init_clk(pce_dev);
	if (*rc)
		goto err_mem;
	*rc = qce_enable_clk(pce_dev);
	if (*rc)
		goto err_enable_clk;

	if (_probe_ce_engine(pce_dev)) {''', '''	r73_qce50_step("mem ok, init clk");
	*rc = __qce_init_clk(pce_dev);
	if (*rc)
		goto err_mem;
	*rc = qce_enable_clk(pce_dev);
	r73_qce50_step("clk enable rc=%d", *rc);
	if (*rc)
		goto err_enable_clk;

	if (_probe_ce_engine(pce_dev)) {''')

rep('''	*rc  = qce_sps_init(pce_dev);
	if (*rc)
		goto err;
	qce_setup_ce_sps_data(pce_dev);
	qce_disable_clk(pce_dev);''', '''	r73_qce50_step("engine ok, sps init");
	*rc  = qce_sps_init(pce_dev);
	r73_qce50_step("sps init rc=%d", *rc);
	if (*rc)
		goto err;
	qce_setup_ce_sps_data(pce_dev);
	qce_disable_clk(pce_dev);''')

if 'linux/delay.h' not in s:
    rep('#include <linux/module.h>\n', '#include <linux/module.h>\n#include <linux/delay.h>\n')
p.write_text(s)
print('patched', p)
