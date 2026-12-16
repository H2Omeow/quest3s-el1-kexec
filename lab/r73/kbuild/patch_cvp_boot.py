#!/usr/bin/env python3
"""R73z62: make the CVP/EVA cold boot survivable after the EL1 handoff.
 - cvp_dsp_thread: drop a DSP request that arrives before the HFI queues exist (it wedged all later ones)
 - __load_fw_to_memory: shut the stock kernel's EVA PAS instance down once before loading ours
 - R73_CVP checkpoints on the power-up / firmware path
usage: patch_cvp_boot.py <kernel src> <backup dir>"""
import os, shutil, sys
src, bak = sys.argv[1:3]
D = src + '/techpack/eva/msm/eva/'
os.makedirs(bak, exist_ok=True)
def edit(name, reps):
    p = D + name; s = open(p).read()
    if 'R73_CVP' in s: sys.exit(name + ': already patched')
    for a, b in reps:
        if s.count(a) != 1: sys.exit('%s: anchor x%d: %r' % (name, s.count(a), a[:70]))
        s = s.replace(a, b)
    shutil.copy2(p, bak); open(p, 'w').write(s); print('patched', name)
CP = '#define R73_CVP(fmt, ...) do { pr_warn("R73_CVP " fmt "\\n", ##__VA_ARGS__); msleep(40); } while (0)\n'
edit('msm_cvp_dsp.c', [(
'''		cvp_dsp_send_hfi_queue();
		goto wait_dsp;
''', '''		cvp_dsp_send_hfi_queue();
		mutex_lock(&me->rx_lock);
		if (me->state == DSP_PROBED &&
		    me->pending_dsp2cpu_cmd.type != CVP_INVALID_RPMSG_TYPE) {
			pr_warn("R73_CVP dsp cmd %d dropped: core not booted\\n",
				me->pending_dsp2cpu_cmd.type);
			me->pending_dsp2cpu_cmd.type = CVP_INVALID_RPMSG_TYPE;
		}
		mutex_unlock(&me->rx_lock);
		goto wait_dsp;
''')])
edit('cvp_fw_load.c', [
('static int __load_fw_to_memory(', CP + 'static bool r73_pas_cleared;\nstatic int __load_fw_to_memory('),
('''	rc = qcom_mdt_load(&pdev->dev, firmware, firmware_name,
''', '''	if (!r73_pas_cleared) {
		r73_pas_cleared = true;
		R73_CVP("pas %d shutdown begin", pas_id);
		rc = qcom_scm_pas_shutdown(pas_id);
		R73_CVP("pas shutdown rc=%d", rc);
	}
	R73_CVP("mdt_load %s phys=%pa size=%zu", firmware_name, &phys, res_size);
	rc = qcom_mdt_load(&pdev->dev, firmware, firmware_name,
'''),
('	rc = qcom_scm_pas_auth_and_reset(pas_id);\n', '	R73_CVP("auth_and_reset begin");\n	rc = qcom_scm_pas_auth_and_reset(pas_id);\n	R73_CVP("auth_and_reset rc=%d", rc);\n'),
])
edit('cvp_hfi.c', [
('static int __load_fw(struct iris_hfi_device *device);\n', CP + 'static int __load_fw(struct iris_hfi_device *device);\n'),
('''	rc = __power_on_controller(device);
	if (rc)
		goto fail_enable_controller;

	rc = __power_on_core(device);
	if (rc)
		goto fail_enable_core;
''', '''	R73_CVP("buses voted");
	rc = __power_on_controller(device);
	R73_CVP("controller on rc=%d", rc);
	if (rc)
		goto fail_enable_controller;

	rc = __power_on_core(device);
	R73_CVP("core on rc=%d", rc);
	if (rc)
		goto fail_enable_core;
'''),
('''	/*Do not access registers before this point!*/
	device->power_enabled = true;
''', '''	R73_CVP("clocks scaled rc=%d", rc);
	/*Do not access registers before this point!*/
	device->power_enabled = true;
'''),
('	dprintk(CVP_CORE, "Done with register set\\n");\n', '	R73_CVP("registers set");\n'),
('''	rc = __interface_queues_init(dev);
	if (rc) {
		dprintk(CVP_ERR, "failed to init queues\\n");
''', '''	R73_CVP("fw loaded");
	rc = __interface_queues_init(dev);
	R73_CVP("queues rc=%d", rc);
	if (rc) {
		dprintk(CVP_ERR, "failed to init queues\\n");
'''),
('''	rc = __boot_firmware(dev);
	if (rc) {
		dprintk(CVP_ERR, "Failed to start core\\n");
''', '''	R73_CVP("boot_firmware begin");
	rc = __boot_firmware(dev);
	R73_CVP("boot_firmware rc=%d", rc);
	if (rc) {
		dprintk(CVP_ERR, "Failed to start core\\n");
'''),
])
