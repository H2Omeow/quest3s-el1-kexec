#!/usr/bin/env python3
"""R73: find out what stops the kernel ~2 s after init's "boot" action.

r73z27/r73z28 go quiet (ACM relay and /data copy both stop) and the device
resets ~10 s later with no panic/die/stall crumb in SDAM. A software deadman
would fire >=30 s after the last progress line, so this looks like a hard
hang. This adds:

* heartbeat: per-CPU pinned timers stamp a per-CPU jiffies value every
  100 ms; an unbound kthread writes, every 100 ms, 24 bytes of text into SDAM
  96..119:  "UUUUU MM NNNNNNNNDDDDDD"
     UUUUU  uptime in 10 ms units
     MM     hex mask of CPUs 0-7 whose timer ran within the last second
     N..    first 8 chars of the action name of the IRQ that fired most
            in the last 100 ms
     D..    that IRQ's count in the last 100 ms (capped at 999999)
  After the reset the last write tells when the kernel stopped, which CPUs
  were still alive and whether an interrupt storm was running.
  kmsg gets "R73_HB" lines when the alive mask changes or a storm starts.
  The heartbeat stops once a die/panic/reboot crumb has been written, so it
  never overwrites one.
* restart handler: any restart that skipped the reboot notifiers (deadman,
  emergency_restart) leaves "RS <comm>" at 72..95.

Applied on top of patch_reboot_reason_oops.py.
usage: patch_reboot_reason_hb.py <qcom-reboot-reason.c>
"""
import sys

p = sys.argv[1]
s = open(p).read()
assert 'r73_die_notify' in s and 'r73_hb' not in s


def rep(old, new):
    global s
    assert s.count(old) == 1, old[:70]
    s = s.replace(old, new, 1)


rep('#include <linux/ptrace.h>\n', '''#include <linux/ptrace.h>
#include <linux/kthread.h>
#include <linux/cpu.h>
#include <linux/timer.h>
#include <linux/percpu.h>
#include <linux/irq.h>
#include <linux/irqdesc.h>
#include <linux/interrupt.h>
#include <linux/kernel_stat.h>
#include <linux/slab.h>
#include <linux/timekeeping.h>
''')

# r73_crumb is the final record for reboot/panic: stop the heartbeat first.
rep('''static void r73_crumb(const char *tag, const char *a, const char *b)
{
	char buf[24];
	int i;
''', '''static bool r73_final;	/* a reboot/panic/die crumb was written: heartbeat stops */

static void r73_crumb(const char *tag, const char *a, const char *b)
{
	char buf[24];
	int i;

	WRITE_ONCE(r73_final, true);
''')

rep('''	r73_die_seen = true;
''', '''	r73_die_seen = true;
	WRITE_ONCE(r73_final, true);
''')

rep('''static int r73_init_cloexec_set(''', '''/* ---- R73 heartbeat (see patch_reboot_reason_hb.py) ---- */
static unsigned int r73_hb_ms = 100;
module_param_named(hb_ms, r73_hb_ms, uint, 0444);
MODULE_PARM_DESC(hb_ms, "R73 handoff: SDAM heartbeat period in ms (0 disables)");
#define R73_HB_OFF 96
static DEFINE_PER_CPU(struct timer_list, r73_hb_timer);
static DEFINE_PER_CPU(unsigned long, r73_hb_stamp);
static struct task_struct *r73_hb_task;
static unsigned int *r73_hb_prev;
static unsigned int r73_hb_nr;

static void r73_hb_tick(struct timer_list *t)
{
	__this_cpu_write(r73_hb_stamp, jiffies);
	mod_timer(t, jiffies + msecs_to_jiffies(100));
}

static void r73_hb_name(unsigned int irq, char *out, size_t len)
{
	struct irq_desc *desc = irq_to_desc(irq);
	unsigned long flags;
	const char *n = NULL;
	size_t i;

	memset(out, 0, len);
	if (!desc) {
		strscpy(out, "-", len);
		return;
	}
	raw_spin_lock_irqsave(&desc->lock, flags);
	if (desc->action && desc->action->name)
		n = desc->action->name;
	if (n)
		strscpy(out, n, len);
	else
		snprintf(out, len, "irq%u", irq);
	raw_spin_unlock_irqrestore(&desc->lock, flags);
	for (i = 0; i < len && out[i]; i++)
		if (out[i] == ' ')
			out[i] = '_';
}

static int r73_hb_fn(void *unused)
{
	unsigned int last_mask = 0xffffffffu, last_storm = ~0u;
	bool first = true;

	while (!kthread_should_stop()) {
		unsigned long now;
		unsigned int mask = 0, best = 0, bi = 0, i, cpu;
		u64 up;
		char name[16], buf[32];

		schedule_timeout_interruptible(msecs_to_jiffies(r73_hb_ms));
		if (READ_ONCE(r73_final))
			continue;
		now = jiffies;
		for_each_online_cpu(cpu) {
			if (cpu < 8 && time_before(now, per_cpu(r73_hb_stamp, cpu) + HZ))
				mask |= 1u << cpu;
		}
		for (i = 0; i < r73_hb_nr; i++) {
			unsigned int c, d;

			if (!irq_to_desc(i))
				continue;
			c = kstat_irqs_usr(i);
			d = c - r73_hb_prev[i];
			r73_hb_prev[i] = c;
			if (!first && d > best) {
				best = d;
				bi = i;
			}
		}
		first = false;
		r73_hb_name(bi, name, 9);
		up = div_u64(ktime_get_boottime_ns(), 10000000ULL);
		memset(buf, 0, sizeof(buf));
		snprintf(buf, 25, "%05u %02x %-8.8s%06u", (unsigned int)(up % 100000),
			 mask & 0xff, name, min(best, 999999u));
		if (!r73_sdam)
			r73_sdam_lookup();
		if (r73_sdam && !READ_ONCE(r73_final)) {
			for (i = 0; i < 3; i++)
				nvmem_device_write(r73_sdam, R73_HB_OFF + 8 * i, 8, buf + 8 * i);
		}
		if (mask != last_mask) {
			pr_warn("R73_HB alive %02x -> %02x\\n", last_mask & 0xff, mask);
			last_mask = mask;
		}
		if (best >= 2000 && bi != last_storm) {
			pr_warn("R73_HB storm irq=%u name=%s n100ms=%u alive=%02x\\n", bi, name, best, mask);
			last_storm = bi;
		}
	}
	return 0;
}

static void r73_hb_start(void)
{
	unsigned int cpu;

	if (!r73_hb_ms)
		return;
	r73_hb_nr = nr_irqs;
	r73_hb_prev = kcalloc(r73_hb_nr, sizeof(*r73_hb_prev), GFP_KERNEL);
	if (!r73_hb_prev)
		return;
	cpus_read_lock();
	for_each_online_cpu(cpu) {
		struct timer_list *t = per_cpu_ptr(&r73_hb_timer, cpu);

		per_cpu(r73_hb_stamp, cpu) = jiffies;
		timer_setup(t, r73_hb_tick, TIMER_PINNED);
		t->expires = jiffies + msecs_to_jiffies(100);
		add_timer_on(t, cpu);
	}
	cpus_read_unlock();
	r73_hb_task = kthread_run(r73_hb_fn, NULL, "r73_hb");
	if (IS_ERR(r73_hb_task))
		r73_hb_task = NULL;
	pr_warn("R73_HB started period=%ums irqs=%u task=%d\\n", r73_hb_ms, r73_hb_nr, r73_hb_task ? 1 : 0);
}

static void r73_hb_stop(void)
{
	unsigned int cpu;

	if (!r73_hb_prev)
		return;
	if (r73_hb_task)
		kthread_stop(r73_hb_task);
	for_each_possible_cpu(cpu) {
		struct timer_list *t = per_cpu_ptr(&r73_hb_timer, cpu);

		if (t->function)
			del_timer_sync(t);
	}
	kfree(r73_hb_prev);
	r73_hb_prev = NULL;
}

/* deadman / emergency_restart skip the reboot notifiers: say so in SDAM */
static int r73_restart_notify(struct notifier_block *nb, unsigned long mode, void *cmd)
{
	char who[TASK_COMM_LEN];

	if (READ_ONCE(r73_final))
		return NOTIFY_DONE;
	get_task_comm(who, current);
	r73_crumb("RS", who, NULL);
	return NOTIFY_DONE;
}

static struct notifier_block r73_restart_nb = {
	.notifier_call = r73_restart_notify,
	.priority = 255,
};

static int r73_init_cloexec_set(''')

rep('''		register_die_notifier(&r73_die_nb);
		pr_warn("R73_SAFE_REBOOT armed''', '''		register_die_notifier(&r73_die_nb);
		register_restart_handler(&r73_restart_nb);
		r73_hb_start();
		pr_warn("R73_SAFE_REBOOT armed''')

rep('''	if (ret && handoff_safe_reboot) {
		unregister_die_notifier(&r73_die_nb);''', '''	if (ret && handoff_safe_reboot) {
		r73_hb_stop();
		unregister_restart_handler(&r73_restart_nb);
		unregister_die_notifier(&r73_die_nb);''')

rep('''	if (handoff_safe_reboot) {
		unregister_die_notifier(&r73_die_nb);
		unregister_reboot_notifier(&r73_safe_reboot_nb);
	}
}
module_exit''', '''	if (handoff_safe_reboot) {
		r73_hb_stop();
		unregister_restart_handler(&r73_restart_nb);
		unregister_die_notifier(&r73_die_nb);
		unregister_reboot_notifier(&r73_safe_reboot_nb);
	}
}
module_exit''')

open(p, 'w').write(s)
print('patched', p)
