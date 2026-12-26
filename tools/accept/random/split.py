"""split.py DIR: random results by kind of shape. scripts on cards that don't revert only have real losses"""
import re,sys,collections,os
D=sys.argv[1]; F=sorted(f for f in os.listdir(D) if f.endswith('.txt') and f!='summary.txt')
P=re.compile(r'^A\|(\w+) R=(\d+) set(=|lower|higher) fill=(\d+)\|script\|([^|]*)\|([^|]*)\|(\S+?)\|(over=[^|]*)\|(.*)$',re.M)
R={}
for f in F:
    d={}
    for m in P.finditer(open(D+'/'+f).read()):
        v={k:float(x) for k,x in re.findall(r'(\w+)=(-?[\d.]+)',m[8])}; rr,fl=int(m[2]),int(m[4]); lap='linear' if fl<=rr else 'ring'
        d[m[5]+m[7]]=(m[3]+' '+lap,v,m[0])
    R[f[:8]]=d
for f,d in R.items():
    c=collections.defaultdict(collections.Counter)
    for k,(g,v,_) in d.items():
        c[g].update(n=1,over=v['over']>0,rows=int(v['over']),wrong=v['high']+v['low']>0,early=v['early']>0,readable=v['readable']>0,aside=v['aside']>0,stuck=v['stuck']>0,crash=v['crash']>0)
    print('##',f); [print(f'  {g:15}',dict(x)) for g,x in sorted(c.items())]
h=next(f for f in R if f.startswith(sys.argv[2])) if len(sys.argv)>2 else None
if h:
    for what in ('over','wrong','readable'):
        L=[(len(m),k) for k,(g,v,m) in R[h].items() if g.startswith('=') and (v['over'] if what=='over' else v['high']+v['low'] if what=='wrong' else v['readable'])]
        print('==',h,what,'with setting = ring:',len(L))
        for _,k in sorted(L)[:int(sys.argv[3]) if len(sys.argv)>3 else 8]:
            print('  ',R[h][k][2][:420]); [print('       ',f,(lambda v:f"over={v['over']:.0f} high={v['high']:.0f} low={v['low']:.0f} gave={v['gave']:.0f} aside={v['aside']:.0f}/{v['readable']:.0f} stuck={v['stuck']:.0f} short={v['short']:.0f} ram={v['ram']:.0f}")(R[f][k][1])) for f in R if f!=h and k in R[f]]
