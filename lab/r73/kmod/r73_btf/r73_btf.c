// SPDX-License-Identifier: GPL-2.0
/*
 * R73 is built without CONFIG_DEBUG_INFO_BTF, so /sys/kernel/btf/vmlinux is
 * missing and libbpf CO-RE programs (Meta's orchestrator) fail with -ESRCH.
 * Export BTF for the core types (task_struct, signal_struct, cred, cgroup),
 * generated from this tree's headers and checked against the real offsets.
 */
#include <linux/module.h>
#include <linux/kobject.h>
#include <linux/sysfs.h>
#include <linux/sched.h>
#include <linux/sched/signal.h>

extern const char r73_btf_start[], r73_btf_end[];
asm(".pushsection .rodata, \"a\"\n.balign 8\nr73_btf_start:\n.incbin \"" R73_BTF_FILE "\"\nr73_btf_end:\n.balign 8\n.popsection\n");

/* regenerate vmlinux.btf (mk.sh) when one of these changes */
static_assert(offsetof(struct task_struct, tgid) == 1476);
static_assert(offsetof(struct task_struct, signal) == 1984);
static_assert(offsetof(struct task_struct, real_cred) == 1904);
static_assert(offsetof(struct task_struct, cgroups) == 2376);
static_assert(sizeof(struct task_struct) == 4800);

static ssize_t r73_btf_read(struct file *f, struct kobject *k, struct bin_attribute *a,
			    char *buf, loff_t off, size_t len)
{
	memcpy(buf, r73_btf_start + off, len); /* sysfs clamps to a->size */
	return len;
}

static struct bin_attribute r73_btf_attr = {
	.attr = { .name = "vmlinux", .mode = 0444 },
	.read = r73_btf_read,
};

static int __init r73_btf_init(void)
{
	struct kobject *k = kobject_create_and_add("btf", kernel_kobj);
	int rc;

	if (!k)
		return -ENOMEM;
	r73_btf_attr.size = r73_btf_end - r73_btf_start;
	rc = sysfs_create_bin_file(k, &r73_btf_attr);
	if (rc)
		kobject_put(k);
	pr_info("R73_BTF rc=%d bytes=%zu\n", rc, r73_btf_attr.size);
	return rc;
}
module_init(r73_btf_init);
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("R73 partial /sys/kernel/btf/vmlinux");
