#!/usr/bin/env python3
"""usage: patch_ufs_suspend_keep.py <tree>
The adopted UFS/ICE state must not lose power, so ufshcd_suspend() refuses every suspend (-EBUSY).
ufshcd.handoff_suspend_keep=1 lets *system* suspend pass with the controller, link and device left
fully on and untouched. Default off = old behaviour. Runtime suspend stays refused."""
import sys
p=sys.argv[1]+'/drivers/scsi/ufs/ufshcd.c'; s=open(p).read()
if 'handoff_suspend_keep' in s: print('already patched'); sys.exit(0)
def r(a,b):
    global s
    assert s.count(a)==1,(s.count(a),a); s=s.replace(a,b)
r('''static bool ufshcd_handoff_crypto_one_shot __read_mostly;
''','''static bool ufshcd_handoff_crypto_one_shot __read_mostly;
static bool ufshcd_handoff_suspend_keep;
module_param_named(handoff_suspend_keep, ufshcd_handoff_suspend_keep, bool, 0644);
MODULE_PARM_DESC(handoff_suspend_keep,
	"Let system suspend pass with the adopted controller left powered and untouched");
static bool ufshcd_handoff_kept;
''')
r('''	if (!hba->is_powered)
		return 0;

	cancel_delayed_work_sync(&hba->rpm_dev_flush_recheck_work);
''','''	if (!hba->is_powered)
		return 0;

	if (ufshcd_crypto_handoff_enabled() && ufshcd_handoff_suspend_keep) {
		if (hba->outstanding_reqs || hba->outstanding_tasks ||
		    pm_runtime_suspended(hba->dev)) {
			dev_err(hba->dev, "handoff: not idle, suspend refused (reqs=%lx tasks=%lx)\\n",
				hba->outstanding_reqs, hba->outstanding_tasks);
			up(&hba->host_sem);
			return -EBUSY;
		}
		dev_info(hba->dev, "handoff: kept on across system suspend\\n");
		ufshcd_handoff_kept = true;
		hba->is_sys_suspended = true;
		return 0; /* host_sem is released by ufshcd_system_resume() */
	}

	cancel_delayed_work_sync(&hba->rpm_dev_flush_recheck_work);
''')
r('''	if (!hba->is_powered || pm_runtime_suspended(hba->dev))
		/*
		 * Let the runtime resume take care of resuming
		 * if runtime suspended.
		 */
		goto out;
	else
		ret = ufshcd_resume(hba, UFS_SYSTEM_PM);
''','''	if (ufshcd_handoff_kept) {
		ufshcd_handoff_kept = false;	/* nothing was turned off */
		goto out;
	}

	if (!hba->is_powered || pm_runtime_suspended(hba->dev))
		/*
		 * Let the runtime resume take care of resuming
		 * if runtime suspended.
		 */
		goto out;
	else
		ret = ufshcd_resume(hba, UFS_SYSTEM_PM);
''')
open(p,'w').write(s); print('patched')
