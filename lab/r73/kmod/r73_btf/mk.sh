#!/bin/bash
# types.c -> preprocessed for arm64 with the kernel's own flags -> asm stripped -> BTF via the bpf target
S=/tmp/claude-1000/s/315621426022/scratchpad; K=/var/tmp/quest-r73/r73src-k2; C=/var/tmp/quest-r73w-kbuild/clang/bin; D=$S/btf; cd $K
INC="-nostdinc -isystem /var/tmp/quest-r73w-kbuild/clang/lib64/clang/14.0.7/include -I./arch/arm64/include -I./arch/arm64/include/generated -I./include -I./drivers/staging/oculus/include -I./drivers/gpu/msm -I./include/linux -I./arch/arm64/include/uapi -I./arch/arm64/include/generated/uapi -I./include/uapi -I./include/generated/uapi -include ./include/linux/kconfig.h -include ./include/linux/compiler_types.h"
F="-D__KERNEL__ -DKASAN_SHADOW_SCALE_SHIFT= -DKBUILD_MODNAME=\"t\" -DKBUILD_BASENAME=\"t\" -DKBUILD_MODFILE=\"t\" -DCONFIG_CC_HAS_K_CONSTRAINT=1 -DARM64_ASM_ARCH=\"armv8.5-a\" -mlittle-endian -fintegrated-as -mbranch-protection=pac-ret+leaf+bti -mgeneral-regs-only -std=gnu89 -fshort-wchar -fsanitize=shadow-call-stack -ffixed-x18 -fsanitize=cfi -flto=thin -fvisibility=default"
$C/clang $INC $F --target=aarch64-linux-gnu -w -E -P $D/types.c -o $D/types.i || exit 1
python3 -I - $D/types.i $D/types2.c <<'PY'
import re,sys
s=open(sys.argv[1]).read(); o=[]; i=0
pat=re.compile(r'"(?:\\.|[^"\\])*"|\b(?:asm|__asm__|__asm)\b')
while True:
    m=pat.search(s,i)
    if not m: o.append(s[i:]); break
    if m[0][0]=='"': o.append(s[i:m.end()]); i=m.end(); continue
    o.append(s[i:m.start()]); j=m.end()
    while s[j]!='(': j+=1
    d=0
    while True:
        c=s[j]
        if c=='"': j=re.compile(r'"(?:\\.|[^"\\])*"').match(s,j).end(); continue
        if c=='(': d+=1
        if c==')':
            d-=1
            if d==0: break
        j+=1
    i=j+1
t=re.sub(r'\bregister (unsigned long current_stack_pointer)',r'extern \1',''.join(o)); open(sys.argv[2],'w').write(t)
PY
$C/clang -target bpf -std=gnu89 -fshort-wchar -ffreestanding -w -O2 -g -ferror-limit=30 -c $D/types2.c -o $D/types.o
