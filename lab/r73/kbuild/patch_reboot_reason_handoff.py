#!/usr/bin/env python3
"""R73: qcom-reboot-reason turns every reboot/halt/power-off into a plain restart.

Under the EL1 handoff a reboot request from Android (e.g. init's
reboot_into_recovery after a vdc failure, or a shutdown) must not leave a
recovery/bootloader reason in the PMIC SDAM nor power the headset off: the next
cold boot has to come up in stock Android without anyone touching the device.
With handoff_safe_reboot (default on) a reboot notifier at INT_MAX priority
logs the request and calls emergency_restart() (the same path as the deadman),
so the other reboot notifiers never write a reason; the panic notifier records
nothing either.
usage: patch_reboot_reason_handoff.py <qcom-reboot-reason.c>
"""
import sys

p = sys.argv[1]
s = open(p).read()
assert 'handoff_safe_reboot' not in s, 'already patched'


def rep(old, new):
    global s
    assert s.count(old) == 1, old[:60]
    s = s.replace(old, new, 1)


rep('''static int qcom_reboot_reason_reboot(struct notifier_block *this,''',
'''static bool handoff_safe_reboot = true;
module_param(handoff_safe_reboot, bool, 0444);
MODULE_PARM_DESC(handoff_safe_reboot, "R73 handoff: every reboot/halt/power-off becomes a plain restart, no reason recorded");

static int r73_safe_reboot_notify(struct notifier_block *nb, unsigned long event, void *data)
{
	const char *cmd = data;

	pr_emerg("R73_SAFE_REBOOT event=%lu cmd=%s: plain restart, no reason recorded\\n",
		 event, cmd ? cmd : "(null)");
	emergency_restart();
	return NOTIFY_DONE;
}

static struct notifier_block r73_safe_reboot_nb = {
	.notifier_call = r73_safe_reboot_notify,
	.priority = INT_MAX,
};

static int qcom_reboot_reason_reboot(struct notifier_block *this,''')

rep('''		struct qcom_reboot_reason, panic_nb);
	struct poweroff_reason *reason;
''', '''		struct qcom_reboot_reason, panic_nb);
	struct poweroff_reason *reason;

	if (handoff_safe_reboot)
		return NOTIFY_DONE;
''')

rep('''module_platform_driver(qcom_reboot_reason_driver);''',
'''static int __init qcom_reboot_reason_init(void)
{
	int ret;

	if (handoff_safe_reboot) {
		register_reboot_notifier(&r73_safe_reboot_nb);
		pr_warn("R73_SAFE_REBOOT armed: reboot/halt/power-off become a plain restart\\n");
	}
	ret = platform_driver_register(&qcom_reboot_reason_driver);
	if (ret && handoff_safe_reboot)
		unregister_reboot_notifier(&r73_safe_reboot_nb);
	return ret;
}
module_init(qcom_reboot_reason_init);

static void __exit qcom_reboot_reason_exit(void)
{
	platform_driver_unregister(&qcom_reboot_reason_driver);
	if (handoff_safe_reboot)
		unregister_reboot_notifier(&r73_safe_reboot_nb);
}
module_exit(qcom_reboot_reason_exit);''')

open(p, 'w').write(s)
print('patched', p)
