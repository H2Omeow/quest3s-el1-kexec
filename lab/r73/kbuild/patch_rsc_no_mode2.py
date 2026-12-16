#!/usr/bin/env python3
"""R73z57: keep the display RSC out of mode 2, and sample the MDP clocks.

After the screen-off handoff the RSC sequencer is still parked in stock's mode 2
(pc=0x2e, solver status2=2), so every mode-2 entry fails with -EBUSY. The error path
(sde_rsc_mode2_exit) re-enables the solver with modes 0/1 allowed, but current_state
stays SDE_RSC_CLK_STATE, so the next CLK request returns early in
sde_rsc_client_state_update() and the solver is never turned off again: the RSC is
free to gate the MDP clock/PLL and the next CTL register access hangs the SoC (z55, z56).
r73_rsc_no_mode2=1 (default) refuses the entry before any register is touched, with the
same return code the failing hardware path gives.
Also: r73_sde_cc_check() samples PLL0 / MDP branch / GDSC for ~25 ms when printing,
and the plane step of the first commit gets finer checkpoints. Applies after patch_display_dcp.py."""
import re
B = '/var/tmp/quest-r73/r73src/techpack/display/msm/'
def sub(f, *prs):
    s = open(B + f).read()
    assert 'r73_rsc_no_mode2' not in s and 'r73_cc_sample' not in s, f
    for o, n in prs:
        assert s.count(o) == 1, (f, s.count(o), o); s = s.replace(o, n)
    open(B + f, 'w').write(s); print('patched', f)
sub('sde_rsc_hw_v3.c',
 ('static int sde_rsc_state_update_v3(struct sde_rsc_priv *rsc,\n',
  '''static unsigned int r73_rsc_no_mode2 = 1;
module_param_named(r73_rsc_no_mode2, r73_rsc_no_mode2, uint, 0644);

static int sde_rsc_state_update_v3(struct sde_rsc_priv *rsc,
'''),
 ('	case SDE_RSC_IDLE_STATE:\n		rc = sde_rsc_mode2_entry_v3(rsc);\n',
  '''	case SDE_RSC_IDLE_STATE:
		if (r73_rsc_no_mode2) { /* stays in CLK state, solver off */
			pr_warn_once("R73_RSC mode2 entry refused\\n");
			return -EBUSY;
		}
		rc = sde_rsc_mode2_entry_v3(rsc);
'''))
s = open(B + 'sde_rsc_hw_v3.c').read()
if 'linux/module.h' not in s and 'linux/moduleparam.h' not in s:
    s = s.replace('#include <linux/', '#include <linux/module.h>\n#include <linux/', 1); open(B + 'sde_rsc_hw_v3.c', 'w').write(s)
# RSC dump callable from the KMS side
s = open(B + 'sde_rsc.c').read(); k = '/* Called at the end of probe, with the event list initialised and resources off. */\n'
assert s.count(k) == 1 and 'r73_rsc_dump_now' not in s
s = s.replace(k, '''void r73_rsc_dump_now(const char *tag)
{
	struct sde_rsc_priv *rsc = rsc_prv_list[SDE_RSC_INDEX];

	if (!rsc || sde_rsc_resource_enable(rsc))
		return;
	r73_rsc_dump(rsc, SDE_RSC_INDEX, tag);
	sde_rsc_resource_disable(rsc);
}

''' + k); open(B + 'sde_rsc.c', 'w').write(s); print('patched sde_rsc.c')
sub('sde/sde_kms.c',
 ('			r73_cc_r(0xf000));\n	return !(mdp & BIT(31)) && (gdsc & BIT(31));\n}\n',
  '''			r73_cc_r(0xf000));
	if (print)
		r73_cc_sample(tag);
	return !(mdp & BIT(31)) && (gdsc & BIT(31));
}
'''),
 ('static bool r73_sde_cc_check(const char *tag, bool print)\n',
  '''void r73_rsc_dump_now(const char *tag);
/* count how often the MDP PLL, branch clock or GDSC reads as off within ~25 ms */
static void r73_cc_sample(const char *tag)
{
	u32 i, v, pll = 0, mdp = 0, gdsc = 0, flips = 0, last = ~0u;

	for (i = 0; i < 4000; i++) {
		v = r73_cc_r(0x0);
		pll += !(v & BIT(31));
		flips += last != ~0u && v != last;
		last = v;
		mdp += !!(r73_cc_r(0x800c) & BIT(31));
		gdsc += !(r73_cc_r(0x9000) & BIT(31));
		udelay(5);
	}
	pr_warn("R73_SDE sample %s n=%u pll_unlocked=%u pll_flips=%u mdp_off=%u gdsc_off=%u\\n",
		tag, i, pll, flips, mdp, gdsc);
	r73_rsc_dump_now(tag);
}

static bool r73_sde_cc_check(const char *tag, bool print)
'''))
s = open(B + 'sde/sde_crtc.c').read()
i = s.index('static void sde_crtc_atomic_begin(struct drm_crtc *crtc,\n		struct drm_crtc_state *old_state)\n{'); j = s.index('\n}\n', i); b = s[i:j]
for o, m in (('	if (!sde_crtc->num_mixers) {\n', 'begin: setup mixers n=%d", sde_crtc->num_mixers'),
             ('	sde_core_perf_crtc_update(crtc, 1, false);\n', 'begin: perf update"'),
             ('	_sde_crtc_blend_setup(crtc, old_state, true);\n', 'begin: blend setup"')):
    assert b.count(o) == 1, o; b = b.replace(o, '	r73_dcp("' + m + ');\n' + o)
s = s[:i] + b + s[j:]
i = s.index('static void sde_crtc_atomic_flush(struct drm_crtc *crtc,\n		struct drm_crtc_state *old_crtc_state)\n{') if 'static void sde_crtc_atomic_flush(struct drm_crtc *crtc,\n		struct drm_crtc_state *old_crtc_state)\n{' in s else -1
print('flush scope', i > 0)
open(B + 'sde/sde_crtc.c', 'w').write(s); print('patched sde_crtc.c')
s = open(B + 'sde/sde_plane.c').read()
o = '	_sde_plane_set_scanout(plane, pstate, &psde->pipe_cfg, fb);\n\n	is_rt ='; assert s.count(o) == 1
s = s.replace(o, '	r73_dcp("plane%d: scanout", plane->base.id);\n' + o)
o = '	_sde_plane_update_properties(plane, crtc, fb);\n\n	return 0;\n'; assert s.count(o) == 1
s = s.replace(o, '	r73_dcp("plane%d: properties", plane->base.id);\n' + o)
k = [m.end() for m in re.finditer(r'^#include .*$', s, re.M)][-1]
s = s[:k] + '\n/* R73 */ extern void r73_dcp(const char *fmt, ...) __printf(1, 2);\n' + s[k:]
open(B + 'sde/sde_plane.c', 'w').write(s); print('patched sde_plane.c')
