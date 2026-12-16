#!/usr/bin/env python3
# R73z43: under the screen-off handoff the cont splash probe (the first MDP CTL
# register read) hard-hangs the SoC intermittently (r73z36, r73z42) with the same
# dispcc/RSC readout as the runs that pass (r73z40/z41, which found no splash:
# en0=0). r73_splash_probe=0 skips the probe, giving that same "no splash" result.
import sys
p = sys.argv[1] + '/techpack/display/msm/sde/sde_kms.c'
s = open(p).read()
if 'r73_splash_probe' in s:
    print('already'); sys.exit(0)
a = 'static void __iomem *r73_cc_base;\n'
assert s.count(a) == 1
s = s.replace(a, '''static bool r73_splash_probe = true;
module_param_named(r73_splash_probe, r73_splash_probe, bool, 0644);
''' + a, 1)
b = '''		if (r73_sde_cc_check("final", false)) {
			ret = sde_rm_cont_splash_res_init(priv, &sde_kms->rm,'''
assert s.count(b) == 1
s = s.replace(b, '''		if (!r73_splash_probe) {
			pr_warn("R73_SDE cont splash probe skipped (r73_splash_probe=0)\\n");
			ret = 0;
		} else if (r73_sde_cc_check("final", false)) {
			ret = sde_rm_cont_splash_res_init(priv, &sde_kms->rm,''', 1)
open(p, 'w').write(s)
print('patched')
