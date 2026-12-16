#!/usr/bin/env python3
"""R73: write-only param init_cloexec=<fd> marks PID 1's <fd> close-on-exec.

The R70 stage hands Android init its rc payload as an inherited directory fd
(123) so the text is reachable only through /proc/1/fd/123. Init never closes
it, so every service inherits it; across a domain transition SELinux swaps it
for its internal null file ("/null") and zygote aborts when forking
system_server ("Not allowlisted (123): /null"). The observer writes 123 here
once PID 1 runs second-stage init (its last exec): init keeps the fd, children
lose it at exec. Applied on top of patch_reboot_reason_handoff.py.
usage: patch_reboot_reason_cloexec.py <qcom-reboot-reason.c>
"""
import sys

p = sys.argv[1]
s = open(p).read()
assert 'handoff_safe_reboot' in s, 'apply patch_reboot_reason_handoff.py first'
assert 'init_cloexec' not in s, 'already patched'


def rep(old, new):
    global s
    assert s.count(old) == 1, old[:60]
    s = s.replace(old, new, 1)


rep('#include <linux/nvmem-consumer.h>\n', '''#include <linux/nvmem-consumer.h>
#include <linux/fdtable.h>
#include <linux/pid.h>
#include <linux/pid_namespace.h>
#include <linux/sched/task.h>
''')

rep('''static int qcom_reboot_reason_reboot(struct notifier_block *this,''',
'''static int r73_init_cloexec_set(const char *val, const struct kernel_param *kp)
{
	struct task_struct *t;
	struct files_struct *files;
	struct fdtable *fdt;
	unsigned int fd;
	int ret;

	ret = kstrtouint(val, 0, &fd);
	if (ret)
		return ret;
	rcu_read_lock();
	t = pid_task(find_pid_ns(1, &init_pid_ns), PIDTYPE_PID);
	if (t)
		get_task_struct(t);
	rcu_read_unlock();
	if (!t)
		return -ESRCH;
	ret = -EBADF;
	task_lock(t);
	files = t->files;
	if (files) {
		spin_lock(&files->file_lock);
		fdt = files_fdtable(files);
		if (fd < fdt->max_fds && rcu_access_pointer(fdt->fd[fd])) {
			__set_bit(fd, fdt->close_on_exec);
			ret = 0;
		}
		spin_unlock(&files->file_lock);
	}
	task_unlock(t);
	put_task_struct(t);
	pr_warn("R73_CLOEXEC pid=1 fd=%u rc=%d\\n", fd, ret);
	return ret;
}

static const struct kernel_param_ops r73_init_cloexec_ops = {
	.set = r73_init_cloexec_set,
};
module_param_cb(init_cloexec, &r73_init_cloexec_ops, NULL, 0200);
MODULE_PARM_DESC(init_cloexec, "R73 handoff: mark this fd of PID 1 close-on-exec");

static int qcom_reboot_reason_reboot(struct notifier_block *this,''')

open(p, 'w').write(s)
print('patched', p)
