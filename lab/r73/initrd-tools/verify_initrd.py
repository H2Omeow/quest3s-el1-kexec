# usage: verify_initrd.py <initrd> <payload dir> <stage img> <observer>
import zlib,os,sys
ini,P,img,obs=sys.argv[1:5]; rd=lambda f:open(f,'rb').read()
d=zlib.decompressobj(31).decompress(rd(ini)); i=0; got={}
while True:
    h=d[i:i+110]; ns=int(h[94:102],16); fs=int(h[54:62],16)
    n=d[i+110:i+110+ns-1].decode(); o=(i+110+ns+3)&~3
    if n=='TRAILER!!!': break
    got[n]=d[o:o+fs]; i=(o+fs+3)&~3
pl={k[12:]:v for k,v in got.items() if k.startswith('r70-payload/')}; fl=os.listdir(P)
print('payload',len(fl),'mismatch',[f for f in fl if pl.get(f)!=rd(f'{P}/{f}')],'extra',sorted(set(pl)-set(fl)),'obs',got['r49-init']==rd(obs),'img',got['r73-stage.img']==rd(img))
