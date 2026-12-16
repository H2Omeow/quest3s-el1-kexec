// SPDX-License-Identifier: GPL-2.0
/* System suspend is untested on R73: hold a wakeup source so Android's autosuspend never enters it.
 * echo 0 > /sys/module/r73_nosuspend/parameters/hold lifts it. */
#include <linux/module.h>
#include <linux/device.h>

static struct wakeup_source *ws;
static bool hold = true;

static int hold_set(const char *val, const struct kernel_param *kp)
{
	int rc = param_set_bool(val, kp);

	if (rc || !ws)
		return rc;
	if (hold)
		__pm_stay_awake(ws);
	else
		__pm_relax(ws);
	pr_info("R73_NOSUSPEND hold=%d\n", hold);
	return 0;
}
static const struct kernel_param_ops hold_ops = { .set = hold_set, .get = param_get_bool };
module_param_cb(hold, &hold_ops, &hold, 0644);

static int __init ns_init(void)
{
	ws = wakeup_source_register(NULL, "r73_no_suspend");
	if (!ws)
		return -ENOMEM;
	if (hold)
		__pm_stay_awake(ws);
	pr_info("R73_NOSUSPEND active hold=%d\n", hold);
	return 0;
}
module_init(ns_init);
MODULE_LICENSE("GPL");
