#!/usr/bin/env python3
"""R73: the memory-dump table is not available after the EL1 handoff, so
msm_dump_data_register_nominidump() returns -EINVAL and cnss_pci_probe() gives up.
Only post-mortem dumps depend on it: log it and keep the descriptor buffer and the
ramdump device, so later firmware-crash handling never sees a NULL buffer."""
import pathlib, shutil, sys
src = pathlib.Path(sys.argv[1]); bak = pathlib.Path(sys.argv[2])
rel = 'drivers/net/wireless/cnss2/main.c'; f = src / rel; s = f.read_text()
if 'R73_CNSS' in s: sys.exit('already patched')
old = '''	if (ret) {
		ret = cnss_ignore_dump_data_reg_fail(ret);
		cnss_pr_err("Failed to setup dump table, %s (%d)\\n",
			    ret ? "Error" : "Ignoring", ret);
		goto free_ramdump;
	}
'''
new = '''	if (ret) {
		/* R73: no dump table after the handoff; Wi-Fi itself does not need it */
		pr_warn("R73_CNSS dump table rc=%d ignored\\n", ret);
		ret = 0;
	}
'''
assert s.count(old) == 1
fn = s[s.index('/**\n * cnss_ignore_dump_data_reg_fail'):s.index('static int cnss_register_ramdump_v2(')]
bak.mkdir(parents=True, exist_ok=True); shutil.copy2(f, bak / 'main.c')
s = s.replace(old, new); s = s.replace(fn, '')
assert 'cnss_ignore_dump_data_reg_fail' not in s
f.write_text(s); print('patched', f)
