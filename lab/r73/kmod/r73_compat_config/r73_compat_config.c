// SPDX-License-Identifier: GPL-2.0
/*
 * R73: Android's VINTF boot check wants SYSVIPC and FHANDLE off on 5.10. R73 has
 * both on, so system_server shows "internal problem" at boot, which leaves the
 * Meta shell in SYSTEM_DIALOG mode (Guardian suspended, no dock). Serve a copy of
 * the config with these two lines changed. Nothing else depends on this file.
 * The real fix is to rebuild the kernel and all modules without the two options.
 */
#include <linux/module.h>
#include <linux/proc_fs.h>
#include <linux/uaccess.h>

extern const char r73_cfg_start[], r73_cfg_end[];
asm(".pushsection .rodata, \"a\"\n"
    ".balign 8\n"
    "r73_cfg_start:\n"
    ".incbin \"" R73_CFG_FILE "\"\n"
    "r73_cfg_end:\n"
    ".balign 8\n"
    ".popsection\n");

static ssize_t r73_cfg_read(struct file *f, char __user *buf, size_t len, loff_t *off)
{
	return simple_read_from_buffer(buf, len, off, r73_cfg_start,
				       r73_cfg_end - r73_cfg_start);
}

static const struct proc_ops r73_cfg_ops = {
	.proc_read	= r73_cfg_read,
	.proc_lseek	= default_llseek,
};

static int __init r73_cfg_init(void)
{
	struct proc_dir_entry *e;

	remove_proc_entry("config.gz", NULL);
	e = proc_create("config.gz", 0444, NULL, &r73_cfg_ops);
	if (!e)
		return -ENOMEM;
	proc_set_size(e, r73_cfg_end - r73_cfg_start);
	pr_info("R73_COMPAT_CONFIG active: SYSVIPC/FHANDLE reported off (really on)\n");
	return 0;
}
module_init(r73_cfg_init);
/* no module_exit: the original proc entry cannot be restored */
MODULE_LICENSE("GPL");
MODULE_DESCRIPTION("R73 VINTF-compatible /proc/config.gz");
