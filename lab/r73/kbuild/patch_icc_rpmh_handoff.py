#!/usr/bin/env python3
"""R73: interconnect providers after an EL1 hot handoff.

qnoc-anorak hard-hangs R73 during probe. Probe casts a "QoS proxy" BCM vote,
enables the NoC clocks and then writes the NoC QoS registers. After the handoff
the RPMh driver suppresses votes (it keeps the inherited ones), so the proxy
vote may never reach RPMh and the QoS write can hit an unpowered NoC.

The QoS registers still hold what the stock kernel programmed (no reset during
the handoff), so with handoff_skip_qos=1 (default) we keep them: no proxy votes,
no QoS clocks, no QoS register writes, and qosbox->initialized=true so the
deferred path in qcom_icc_set() never writes them either.

handoff_trace=1 (default) logs every probe step as "R73_QNOC ..." and sleeps
briefly after each line so the USB serial stream can flush before a possible hang.
Usage: patch_icc_rpmh_handoff.py <kernel src>
"""
import sys
from pathlib import Path

p = Path(sys.argv[1]) / 'drivers/interconnect/qcom/icc-rpmh.c'
s = p.read_text()
assert 'handoff_skip_qos' not in s, 'already patched'


def rep(old, new, count=1):
    global s
    assert s.count(old) == count, (old[:60], s.count(old))
    s = s.replace(old, new)


rep('''static LIST_HEAD(qnoc_probe_list);
static DEFINE_MUTEX(probe_list_lock);''', '''static LIST_HEAD(qnoc_probe_list);
static DEFINE_MUTEX(probe_list_lock);

/* R73: see drivers/interconnect/qcom/icc-rpmh.c handoff notes below. */
static bool icc_handoff_skip_qos = true;
module_param_named(handoff_skip_qos, icc_handoff_skip_qos, bool, 0444);
MODULE_PARM_DESC(handoff_skip_qos,
		 "Keep the QoS programmed by the previous kernel after an EL1 handoff");
static bool icc_handoff_trace = true;
module_param_named(handoff_trace, icc_handoff_trace, bool, 0644);
MODULE_PARM_DESC(handoff_trace, "Log interconnect probe steps (R73_QNOC)");

#define r73_qnoc_step(dev, fmt, ...)					\\
	do {								\\
		if (icc_handoff_trace) {				\\
			dev_warn(dev, "R73_QNOC " fmt "\\n", ##__VA_ARGS__);	\\
			msleep(40);					\\
		}							\\
	} while (0)''')

rep('#include <linux/clk.h>\n', '#include <linux/clk.h>\n#include <linux/delay.h>\n')

# probe: trace + skip QoS deps / writes
rep('''	qp->regmap = qcom_icc_rpmh_map(pdev, desc);
	if (IS_ERR(qp->regmap))
		return PTR_ERR(qp->regmap);

	qp->num_clks = devm_clk_bulk_get_all(qp->dev, &qp->clks);
	if (qp->num_clks < 0)
		return qp->num_clks;

	ret = icc_provider_add(provider);''', '''	r73_qnoc_step(&pdev->dev, "voters ok num=%zu skip_qos=%d", qp->num_voters,
		      icc_handoff_skip_qos);
	qp->regmap = qcom_icc_rpmh_map(pdev, desc);
	if (IS_ERR(qp->regmap))
		return PTR_ERR(qp->regmap);

	qp->num_clks = devm_clk_bulk_get_all(qp->dev, &qp->clks);
	if (qp->num_clks < 0)
		return qp->num_clks;
	r73_qnoc_step(&pdev->dev, "regmap+clks ok clks=%d", qp->num_clks);

	ret = icc_provider_add(provider);''')

rep('''	for (i = 0; i < qp->num_bcms; i++)
		qcom_icc_bcm_init(qp->bcms[i], &pdev->dev);

	ret = enable_qos_deps(qp);
	if (ret)
		goto provider_del;
''', '''	for (i = 0; i < qp->num_bcms; i++)
		qcom_icc_bcm_init(qp->bcms[i], &pdev->dev);
	r73_qnoc_step(&pdev->dev, "provider added bcms=%zu nodes=%zu", qp->num_bcms, num_nodes);

	if (!icc_handoff_skip_qos) {
		ret = enable_qos_deps(qp);
		if (ret)
			goto provider_del;
		r73_qnoc_step(&pdev->dev, "qos deps enabled");
	}
''')

rep('''		if (qnodes[i]->qosbox) {
			qnodes[i]->noc_ops->set_qos(qnodes[i]);
			qnodes[i]->qosbox->initialized = true;
		}
''', '''		if (qnodes[i]->qosbox) {
			if (!icc_handoff_skip_qos) {
				r73_qnoc_step(&pdev->dev, "set_qos %s", qnodes[i]->name);
				qnodes[i]->noc_ops->set_qos(qnodes[i]);
			}
			qnodes[i]->qosbox->initialized = true;
		}
''')

rep('''	data->num_nodes = num_nodes;

	disable_qos_deps(qp);
''', '''	data->num_nodes = num_nodes;

	if (!icc_handoff_skip_qos)
		disable_qos_deps(qp);
	r73_qnoc_step(&pdev->dev, "nodes added");
''')

rep('''	clk_bulk_disable_unprepare(qp->num_clks, qp->clks);
	clk_bulk_put_all(qp->num_clks, qp->clks);
provider_del:''', '''	if (!icc_handoff_skip_qos)
		clk_bulk_disable_unprepare(qp->num_clks, qp->clks);
	clk_bulk_put_all(qp->num_clks, qp->clks);
provider_del:''')

# sync_state: trace the final BCM commit
rep('''	list_for_each_entry(qp, &qnoc_probe_list, probe_list) {
		int i;

		for (i = 0; i < qp->num_voters; i++)
			qcom_icc_bcm_voter_clear_init(qp->voters[i]);
''', '''	r73_qnoc_step(dev, "sync_state providers=%d", num_providers);
	list_for_each_entry(qp, &qnoc_probe_list, probe_list) {
		int i;

		for (i = 0; i < qp->num_voters; i++)
			qcom_icc_bcm_voter_clear_init(qp->voters[i]);
''')
rep('''				qcom_icc_bcm_voter_commit(voter);
			}
		}
	}

	mutex_unlock(&probe_list_lock);
}''', '''				qcom_icc_bcm_voter_commit(voter);
			}
		}
	}
	r73_qnoc_step(dev, "sync_state done");

	mutex_unlock(&probe_list_lock);
}''')

p.write_text(s)
print('patched', p)
