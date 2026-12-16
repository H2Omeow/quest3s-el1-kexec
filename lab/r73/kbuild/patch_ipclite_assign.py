#!/usr/bin/env python3
"""usage: patch_ipclite_assign.py <tree>   source form of the binary patch in ird/ipclite.ko:
after the EL1 handoff TZ refuses hyp_assign for the ipclite memory (it is still shared from stock); go on."""
import sys
p=sys.argv[1]+'/drivers/media/platform/msm/synx/ipclite.c'; s=open(p).read()
a='''		IPCLITE_OS_LOG(IPCLITE_ERR, "hyp assign for ipcmem failed\\n");
		return ret;
	}
'''
b='''		/* R73: refused after the EL1 handoff, the memory is already shared with the CDSP */
		pr_warn("ipclite: hyp assign for ipcmem failed %d, ignored\\n", ret);
		ret = 0;
	}
'''
if b in s: print('already patched'); sys.exit(0)
assert s.count(a)==1; open(p,'w').write(s.replace(a,b)); print('patched')
