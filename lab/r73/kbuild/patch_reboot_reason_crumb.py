#!/usr/bin/env python3
"""R73: leave a breadcrumb for who reset the handoff kernel.

r73z22/z23 reset ~80 ms after init's "boot" action with nothing on the ACM
relay: the safe-reboot notifier restarts at once, and a panic stops every CPU.
Now the reboot notifier logs caller comm/pid, dumps the stack, writes
"RB <comm> <cmd>" into SDAM bytes 72..95 (the TXT48 window run_handoff reads
back on stock) and sleeps 1.5 s so the relay drains before the restart. The
panic notifier writes "PN <msg>" there (the window is otherwise the observer's
SEPOL text). Applied on top of patch_reboot_reason_cloexec.py.
usage: patch_reboot_reason_crumb.py <qcom-reboot-reason.c>
"""
import sys

p = sys.argv[1]
s = open(p).read()
assert 'R73_SAFE_REBOOT' in s and 'r73_crumb' not in s


def rep(old, new):
    global s
    assert s.count(old) == 1, old[:70]
    s = s.replace(old, new, 1)


rep('#include <linux/sched/task.h>\n', '''#include <linux/sched/task.h>
#include <linux/delay.h>
#include <linux/sched.h>
#include <linux/device.h>
''')

rep('''static int r73_safe_reboot_notify(struct notifier_block *nb, unsigned long event, void *data)
{
	const char *cmd = data;

	pr_emerg("R73_SAFE_REBOOT event=%lu cmd=%s: plain restart, no reason recorded\\n",
		 event, cmd ? cmd : "(null)");
	emergency_restart();
	return NOTIFY_DONE;
}
''', '''/* pmk8550 SDAM the observer also writes; bytes 72..95 are cleared before exec */
#define R73_SDAM_OF_PATH "/soc/qcom,spmi@c42d000/qcom,pmk8550@0/sdam@8500"
#define R73_CRUMB_OFF 72
static struct nvmem_device *r73_sdam;

static void r73_sdam_lookup(void)
{
	struct device_node *np;
	struct nvmem_device *nv;

	if (r73_sdam)
		return;
	np = of_find_node_by_path(R73_SDAM_OF_PATH);
	if (!np) {
		pr_warn("R73_SAFE_REBOOT breadcrumb: sdam node missing\\n");
		return;
	}
	nv = nvmem_device_find(np, device_match_of_node);
	of_node_put(np);
	if (IS_ERR_OR_NULL(nv)) {
		pr_warn("R73_SAFE_REBOOT breadcrumb: sdam lookup failed %ld\\n", PTR_ERR(nv));
		return;
	}
	r73_sdam = nv;
	pr_warn("R73_SAFE_REBOOT breadcrumb: sdam ready\\n");
}

static void r73_crumb(const char *tag, const char *a, const char *b)
{
	char buf[24];
	int i;

	if (!r73_sdam)
		r73_sdam_lookup();	/* SDAM may register after this module */
	if (!r73_sdam)
		return;
	memset(buf, 0, sizeof(buf));
	snprintf(buf, sizeof(buf), "%s %s %s", tag, a ? a : "", b ? b : "");
	for (i = 0; i < 3; i++)
		nvmem_device_write(r73_sdam, R73_CRUMB_OFF + 8 * i, 8, buf + 8 * i);
}

static int r73_safe_reboot_notify(struct notifier_block *nb, unsigned long event, void *data)
{
	const char *cmd = data;
	char who[TASK_COMM_LEN];

	get_task_comm(who, current);
	pr_emerg("R73_SAFE_REBOOT event=%lu cmd=%s by=%s pid=%d: plain restart in 1.5s, no reason recorded\\n",
		 event, cmd ? cmd : "(null)", who, task_pid_nr(current));
	r73_crumb(event == SYS_RESTART ? "RB" : (event == SYS_HALT ? "RH" : "RO"), who, cmd);
	dump_stack();
	msleep(1500);
	emergency_restart();
	return NOTIFY_DONE;
}
''')

rep('''	if (handoff_safe_reboot)
		return NOTIFY_DONE;
''', '''	if (handoff_safe_reboot) {
		r73_crumb("PN", ptr, NULL);
		return NOTIFY_DONE;
	}
''')
rep('''		register_reboot_notifier(&r73_safe_reboot_nb);
''', '''		r73_sdam_lookup();
		register_reboot_notifier(&r73_safe_reboot_nb);
''')
open(p, 'w').write(s)
print('patched', p)
