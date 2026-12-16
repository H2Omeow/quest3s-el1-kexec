#!/usr/bin/env python3
# R73: kgsl_iommu_bind 在交接后静默失败，其错误路径 of_platform_depopulate -> component_del
# 与外层 component_master_add_with_match 持有的 component_mutex 自锁(PID1 永久 D 状态)。
# 1) 每个失败点打 R73_KGSL(带返回值);2) 失败时不 depopulate(避免自锁，probe 正常返回错误)。
# 用法: patch_kgsl_iommu_trace.py <r73src>
import sys, pathlib
p = pathlib.Path(sys.argv[1]) / 'drivers/gpu/msm/kgsl_iommu.c'
s = p.read_text()

def rep(old, new):
    global s
    assert s.count(old) == 1, old[:80]
    s = s.replace(old, new, 1)

def rep_in(start, old, new):
    """Replace once inside the function that begins with `start` (up to the next '\n}\n')."""
    global s
    a = s.index(start); b = s.index('\n}\n', a)
    body = s[a:b]
    assert body.count(old) == 1, old[:80]
    s = s[:a] + body.replace(old, new, 1) + s[b:]

SETUP = 'static int kgsl_iommu_setup_context(struct kgsl_mmu *mmu,'

# setup_context: name every silent failure
rep_in(SETUP, '''	pdev = of_find_device_by_node(node);
	ret = of_dma_configure(&pdev->dev, node, true);
	of_node_put(node);

	if (ret)
		return ret;
''', '''	pdev = of_find_device_by_node(node);
	ret = of_dma_configure(&pdev->dev, node, true);
	of_node_put(node);

	if (ret) {
		dev_warn(&device->pdev->dev, "R73_KGSL %s of_dma_configure ret=%d\\n", name, ret);
		return ret;
	}
''')
rep_in(SETUP, '''	context->domain = iommu_domain_alloc(&platform_bus_type);
	if (!context->domain) {
		/*FIXME: Put back the pdev here? */
		return -ENODEV;
	}
''', '''	context->domain = iommu_domain_alloc(&platform_bus_type);
	if (!context->domain) {
		dev_warn(&device->pdev->dev, "R73_KGSL %s iommu_domain_alloc NULL\\n", name);
		/*FIXME: Put back the pdev here? */
		return -ENODEV;
	}
''')
rep_in(SETUP, '''	ret = iommu_attach_device(context->domain, &context->pdev->dev);
	if (ret) {
		/* FIXME: put back the device here? */''', '''	ret = iommu_attach_device(context->domain, &context->pdev->dev);
	dev_warn(&device->pdev->dev, "R73_KGSL %s iommu_attach_device ret=%d\\n", name, ret);
	if (ret) {
		/* FIXME: put back the device here? */''')
rep_in(SETUP, '''	context->cb_num = _iommu_domain_context_bank(context->domain);

	if (context->cb_num >= 0)
		return 0;
''', '''	context->cb_num = _iommu_domain_context_bank(context->domain);
	dev_warn(&device->pdev->dev, "R73_KGSL %s cb_num=%d\\n", name, context->cb_num);

	if (context->cb_num >= 0)
		return 0;
''')

# user context / default pagetable
rep('''	ret = kgsl_iommu_setup_context(mmu, node, &iommu->user_context,
		"gfx3d_user", kgsl_iommu_default_fault_handler);
	if (ret)
		return ret;
''', '''	ret = kgsl_iommu_setup_context(mmu, node, &iommu->user_context,
		"gfx3d_user", kgsl_iommu_default_fault_handler);
	if (ret) {
		dev_warn(&device->pdev->dev, "R73_KGSL user context ret=%d\\n", ret);
		return ret;
	}
''')
rep('''	if ((ret < 0) && ADRENO_FEATURE(adreno_dev, ADRENO_LPAC))
		goto err;

	/*
	 * FIXME: If adreno_smmu->cookie wasn't initialized then we can't do
	 * IOPGTABLE
	 */

	/* Make the default pagetable */
	mmu->defaultpagetable = kgsl_iommu_default_pagetable(mmu);
	if (IS_ERR(mmu->defaultpagetable))
		return PTR_ERR(mmu->defaultpagetable);
''', '''	if (ret < 0)
		dev_warn(&device->pdev->dev, "R73_KGSL lpac context ret=%d lpac_feature=%d\\n",
			 ret, ADRENO_FEATURE(adreno_dev, ADRENO_LPAC) ? 1 : 0);
	if ((ret < 0) && ADRENO_FEATURE(adreno_dev, ADRENO_LPAC))
		goto err;

	/*
	 * FIXME: If adreno_smmu->cookie wasn't initialized then we can't do
	 * IOPGTABLE
	 */

	/* Make the default pagetable */
	mmu->defaultpagetable = kgsl_iommu_default_pagetable(mmu);
	dev_warn(&device->pdev->dev, "R73_KGSL default pagetable ret=%ld va48=%d iopgtable=%d\\n",
		 IS_ERR(mmu->defaultpagetable) ? PTR_ERR(mmu->defaultpagetable) : 0L,
		 iommu->gpu_va48, test_bit(KGSL_MMU_IOPGTABLE, &mmu->features) ? 1 : 0);
	if (IS_ERR(mmu->defaultpagetable))
		return PTR_ERR(mmu->defaultpagetable);
''')

# bind: no depopulate on failure (it self-deadlocks on component_mutex)
rep('''	ret = iommu_probe_user_context(device, node);
	if (ret) {
		of_platform_depopulate(&pdev->dev);
		goto err;
	}
''', '''	ret = iommu_probe_user_context(device, node);
	if (ret) {
		/*
		 * R73: of_platform_depopulate() here removes the kgsl-iommu
		 * children, whose remove calls component_del() while
		 * component_master_add_with_match() above us still holds
		 * component_mutex: PID1 deadlocks. Keep the children.
		 */
		dev_warn(&device->pdev->dev, "R73_KGSL probe_user_context ret=%d (no depopulate)\\n", ret);
		goto err;
	}
''')
p.write_text(s)
print('patched', p)
