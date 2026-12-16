#!/usr/bin/env python3
"""R73: catch the oops behind "PN Oops: Fatal exception" (r73z24).

A die notifier logs pc/lr symbols and the task, writes them into SDAM
(72..95: "<pc sym>", 104..127: "<comm> <lr sym>"), dumps the stack (the
arm64 unwinder walks through the exception frame into the faulting code) and
spins 2 s with the other CPUs still running, so the ACM relay can drain it.
The panic crumb no longer overwrites a die crumb.
Applied on top of patch_reboot_reason_crumb.py.
usage: patch_reboot_reason_oops.py <qcom-reboot-reason.c>
"""
import sys

p = sys.argv[1]
s = open(p).read()
assert 'r73_crumb' in s and 'r73_die_notify' not in s


def rep(old, new):
    global s
    assert s.count(old) == 1, old[:70]
    s = s.replace(old, new, 1)


rep('#include <linux/device.h>\n', '''#include <linux/device.h>
#include <linux/kdebug.h>
#include <linux/ptrace.h>
''')

rep('''static int r73_safe_reboot_notify(''', '''static bool r73_die_seen;

static void r73_crumb_at(unsigned int off, const char *text)
{
	char buf[24];
	int i;

	if (!r73_sdam)
		r73_sdam_lookup();
	if (!r73_sdam)
		return;
	memset(buf, 0, sizeof(buf));
	strscpy(buf, text, sizeof(buf));
	for (i = 0; i < 3; i++)
		nvmem_device_write(r73_sdam, off + 8 * i, 8, buf + 8 * i);
}

static int r73_die_notify(struct notifier_block *nb, unsigned long val, void *data)
{
	struct die_args *args = data;
	struct pt_regs *regs = args ? args->regs : NULL;
	char comm[TASK_COMM_LEN];
	char t[64];

	if (val != DIE_OOPS || !regs || r73_die_seen)
		return NOTIFY_DONE;
	r73_die_seen = true;
	get_task_comm(comm, current);
	pr_emerg("R73_OOPS str=%s pc=%pS lr=%pS comm=%s pid=%d cpu=%d\\n",
		 args->str ? args->str : "", (void *)instruction_pointer(regs),
		 (void *)regs->regs[30], comm, task_pid_nr(current), raw_smp_processor_id());
	snprintf(t, sizeof(t), "%pS", (void *)instruction_pointer(regs));
	r73_crumb_at(R73_CRUMB_OFF, t);
	snprintf(t, sizeof(t), "%s %pS", comm, (void *)regs->regs[30]);
	r73_crumb_at(104, t);
	dump_stack();
	mdelay(2000);
	return NOTIFY_DONE;
}

static struct notifier_block r73_die_nb = {
	.notifier_call = r73_die_notify,
	.priority = INT_MAX,
};

static int r73_safe_reboot_notify(''')

rep('''		r73_crumb("PN", ptr, NULL);
''', '''		if (!r73_die_seen)
			r73_crumb("PN", ptr, NULL);
''')
rep('''		r73_sdam_lookup();
		register_reboot_notifier(&r73_safe_reboot_nb);
''', '''		r73_sdam_lookup();
		register_reboot_notifier(&r73_safe_reboot_nb);
		register_die_notifier(&r73_die_nb);
''')
rep('''	if (ret && handoff_safe_reboot)
		unregister_reboot_notifier(&r73_safe_reboot_nb);
''', '''	if (ret && handoff_safe_reboot) {
		unregister_die_notifier(&r73_die_nb);
		unregister_reboot_notifier(&r73_safe_reboot_nb);
	}
''')
rep('''	platform_driver_unregister(&qcom_reboot_reason_driver);
	if (handoff_safe_reboot)
		unregister_reboot_notifier(&r73_safe_reboot_nb);
}''', '''	platform_driver_unregister(&qcom_reboot_reason_driver);
	if (handoff_safe_reboot) {
		unregister_die_notifier(&r73_die_nb);
		unregister_reboot_notifier(&r73_safe_reboot_nb);
	}
}''')
open(p, 'w').write(s)
print('patched', p)
