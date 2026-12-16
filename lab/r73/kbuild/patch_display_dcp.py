#!/usr/bin/env python3
"""R73z56: checkpoints along the first display commit (R73_DCP lines).
r73z55 hard-hung within 200 ms of the first composer commit. Every step announces
itself BEFORE it runs and then sleeps r73_cp_ms so the line reaches /data.
Params (msm_drm): r73_dcp_left = how many checkpoints are still printed (0 = off)."""
import re, sys
B = '/var/tmp/quest-r73/r73src/techpack/display/msm/'
DECL = '\n/* R73 */ extern void r73_dcp(const char *fmt, ...) __printf(1, 2);\n'
def patch(f, subs, decl=True):
    s = open(B + f).read()
    if 'r73_dcp(' in s: sys.exit(f + ' already patched')
    for scope, old, new in subs:
        i = s.index(scope) if scope else 0
        assert not scope or s.count(scope) == 1, (f, 'scope', scope, s.count(scope))
        j = s.find('\n}\n', i) if scope else len(s)
        body = s[i:j]
        assert body.count(old) == 1, (f, scope, old, body.count(old))
        s = s[:i] + body.replace(old, new) + s[j:]
    if decl:
        k = [m.end() for m in re.finditer(r'^#include .*$', s, re.M)][-1]
        # the last include may sit inside an #if: put the declaration before the first function instead
        s = s[:k] + DECL + s[k:] if s[:k].count('#if') == s[:k].count('#endif') else s
        assert 'extern void r73_dcp' in s, f
    open(B + f, 'w').write(s); print('patched', f, len(subs))
def before(t, msg, ind='\t'): return (t, ind + 'r73_dcp(' + msg + ');\n' + t)
def b(scope, t, msg, ind='\t'): return (scope,) + before(t, msg, ind)

patch('sde/sde_kms.c', [
 (None, 'static void sde_kms_prepare_commit(struct msm_kms *kms,\n', '''static int r73_dcp_left = 160;
module_param_named(r73_dcp_left, r73_dcp_left, int, 0644);
void r73_dcp(const char *fmt, ...)
{
	struct va_format vaf;
	va_list args;

	if (r73_dcp_left <= 0)
		return;
	r73_dcp_left--;
	va_start(args, fmt);
	vaf.fmt = fmt;
	vaf.va = &args;
	pr_warn("R73_DCP %pV\\n", &vaf);
	va_end(args);
	if (r73_cp_ms && !in_atomic() && !irqs_disabled())
		msleep(r73_cp_ms);
}

static void sde_kms_prepare_commit(struct msm_kms *kms,
'''),
 b('static void sde_kms_prepare_commit(struct msm_kms *kms,\n		struct drm_atomic_state *state)\n{', '	rc = pm_runtime_get_sync(sde_kms->dev->dev);\n', '"prepare: pm_runtime_get active=%d", pm_runtime_active(sde_kms->dev->dev)'),
 b('static void sde_kms_prepare_commit(struct msm_kms *kms,\n		struct drm_atomic_state *state)\n{', '	if (sde_kms->first_kickoff) {\n', '"prepare: powered rc=%d first=%d", rc, sde_kms->first_kickoff);\n	if (r73_dcp_left > 0)\n		r73_sde_cc_check("commit", true'),
 b('static void sde_kms_prepare_commit(struct msm_kms *kms,\n		struct drm_atomic_state *state)\n{', '	sde_kms_prepare_secure_transition(kms, state);\n', '"prepare: secure transition"'),
], decl=False)
C = 'static void complete_commit(struct msm_commit *c)'
E = 'static void msm_atomic_helper_commit_modeset_enables(struct drm_device *dev,'
patch('msm_atomic.c', [
 b(C, '	drm_atomic_helper_wait_for_fences(dev, state, false);\n', '"commit: begin, wait fences"'),
 b(C, '	msm_atomic_helper_commit_modeset_disables(dev, state);\n', '"commit: modeset disables"'),
 b(C, '	drm_atomic_helper_commit_planes(dev, state,\n', '"commit: planes"'),
 b(C, '	msm_atomic_helper_commit_modeset_enables(dev, state);\n', '"commit: modeset enables"'),
 b(C, '	msm_atomic_wait_for_commit_done(dev, state);\n', '"commit: wait done"'),
 b(C, '	kms->funcs->complete_commit(kms, state);\n', '"commit: complete"'),
 b(E, '			if (funcs->atomic_enable)\n', '"enables: crtc %d", crtc->base.id', '\t\t\t'),
 b(E, '		drm_bridge_chain_pre_enable(bridge);\n', '"enables: bridge pre_enable"', '\t\t'),
 b(E, '		if (funcs->enable)\n', '"enables: encoder enable"', '\t\t'),
 b(E, '		kms->funcs->commit(kms, old_state);\n', '"enables: kms commit (kickoff)"', '\t\t'),
 b(E, '		drm_bridge_chain_enable(bridge);\n', '"enables: bridge enable"', '\t\t'),
])
patch('dsi/dsi_drm.c', [
 b('static void dsi_bridge_pre_enable(struct drm_bridge *bridge)\n{', '	rc = dsi_display_set_mode(c_bridge->display,\n', '"dsi: set_mode"'),
 b('static void dsi_bridge_pre_enable(struct drm_bridge *bridge)\n{', '	rc = dsi_display_splash_res_cleanup(c_bridge->display);\n', '"dsi: splash cleanup"'),
])
P = 'int dsi_display_prepare(struct dsi_display *display)\n{'; N = 'int dsi_display_enable(struct dsi_display *display)\n{'
Y = 'int dsi_display_phy_enable(struct dsi_display *display, enum dsi_phy_pll_source m_src)\n{'
patch('dsi/dsi_display.c', [
 (P, '	if (!display->trusted_vm_env)\n', '	r73_dcp("dsi: isr configure");\n	if (!display->trusted_vm_env)\n'),
 b(P, '		rc = dsi_display_mgr_panel_pre_prepare(display);\n', '"dsi: panel pre_prepare"', '\t\t'),
 b(P, '	rc = dsi_display_clk_ctrl(display->dsi_clk_handle,\n			DSI_CORE_CLK, DSI_CLK_ON);\n', '"dsi: core clk on"'),
 b(P, '		rc = dsi_display_mgr_phy_enable(display);\n', '"dsi: phy enable"', '\t\t'),
 b(P, '	rc = dsi_display_ctrl_init(display);\n', '"dsi: ctrl init"'),
 b(P, '	rc = dsi_display_ctrl_host_enable(display);\n', '"dsi: host enable"'),
 b(P, '	rc = dsi_display_clk_ctrl(display->dsi_clk_handle,\n			DSI_LINK_CLK, DSI_CLK_ON);\n', '"dsi: link clk on"'),
 b(P, '		rc = dsi_display_soft_reset(display);\n', '"dsi: soft reset"', '\t\t'),
 b(P, '			rc = dsi_panel_prepare(display->panel);\n', '"dsi: panel prepare"', '\t\t\t'),
 b(N, '		rc = dsi_panel_enable(display->panel);\n', '"dsi: panel enable (init cmds)"', '\t\t'),
 b(N, '		rc = dsi_panel_update_pps(display->panel);\n', '"dsi: pps"', '\t\t'),
 b(N, '		rc = dsi_display_vid_engine_enable(display);\n', '"dsi: video engine"', '\t\t'),
 b(Y, '	rc = dsi_phy_enable(m_ctrl->phy, &display->config,\n', '"phy: master"'),
 b(Y, '		rc = dsi_phy_enable(ctrl->phy, &display->config,\n', '"phy: slave"', '\t\t'),
])
W = 'static int dsi_panel_power_on(struct dsi_panel *panel)\n{'
patch('dsi/dsi_panel.c', [
 b(W, '	rc = dsi_pwr_enable_regulator(&panel->power_info, true);\n', '"panel: regulators"'),
 b(W, '	rc = dsi_panel_set_pinctrl_state(panel, true);\n', '"panel: pinctrl"'),
 b(W, '	rc = dsi_panel_reset(panel);\n', '"panel: reset"'),
])
L = 'static int dsi_display_link_clk_enable(struct dsi_link_clks *clks,'
patch('dsi/dsi_clk_manager.c', [
 b(L, '		rc = dsi_link_lp_clk_start(&m_clks->lp_clks, master_ndx);\n', '"clk: link lp"', '\t\t'),
 b(L, '			mngr->phy_config_cb(mngr->priv_data, true);\n', '"clk: phy configure"', '\t\t\t'),
 b(L, '			mngr->phy_pll_toggle_cb(mngr->priv_data, true);\n', '"clk: pll on"', '\t\t\t'),
 b(L, '		rc = dsi_link_hs_clk_start(&m_clks->hs_clks,\n', '"clk: link hs"', '\t\t'),
])
V = 'static void sde_encoder_virt_enable(struct drm_encoder *drm_enc)\n{'
patch('sde/sde_encoder.c', [
 b(V, '	ret = sde_encoder_resource_control(drm_enc, SDE_ENC_RC_EVENT_KICKOFF);\n', '"enc: resource control"'),
 b(V, '	sde_encoder_populate_encoder_phys(drm_enc, sde_enc, msm_mode);\n', '"enc: populate phys"'),
 b(V, '	_sde_encoder_virt_enable_helper(drm_enc);\n', '"enc: enable helper"'),
])
K = 'void sde_crtc_commit_kickoff(struct drm_crtc *crtc,\n		struct drm_crtc_state *old_state)\n{'
patch('sde/sde_crtc.c', [
 b(K, '		if (sde_encoder_prepare_for_kickoff(encoder, &params))\n', '"crtc: prepare kickoff"', '\t\t'),
 b(K, '		sde_encoder_kickoff(encoder, true);\n', '"crtc: encoder kickoff"', '\t\t'),
])
