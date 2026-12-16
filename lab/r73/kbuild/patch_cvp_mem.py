#!/usr/bin/env python3
"""R73z63: cdsp_eva_region is outside R73's mapped RAM, so the mem-cdsp device had no memory and
__interface_dsp_queues_init() dereferenced a NULL device. Use the default CMA pool (<4GB) instead."""
import os, shutil, sys
src, bak = sys.argv[1:3]; D = src + '/techpack/eva/msm/eva/'; os.makedirs(bak, exist_ok=True)
def edit(name, a, b):
    p = D + name; s = open(p).read()
    if 'R73_CVP mem-cdsp' in s: sys.exit(name + ': already patched')
    if s.count(a) != 1: sys.exit('%s anchor x%d' % (name, s.count(a)))
    shutil.copy2(p, bak); open(p, 'w').write(s.replace(a, b)); print('patched', name)
edit('msm_cvp_res_parse.c', '''				"Failed to initialize reserved mem, ret %d\\n",
				ret);
			return ret;
		}
''', '''				"Failed to initialize reserved mem, ret %d\\n",
				ret);
			ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
			pr_warn("R73_CVP mem-cdsp uses the default CMA pool, mask rc=%d\\n", ret);
			if (ret)
				return ret;
		}
''')
edit('cvp_hfi.c', '''	// Allocate dsp queues from CDSP device memory
''', '''	if (!dev->res->mem_cdsp.dev) {
		pr_err("R73_CVP mem-cdsp device missing\\n");
		return -ENODEV;
	}
	// Allocate dsp queues from CDSP device memory
''')
