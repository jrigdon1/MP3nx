"""Apply KartPadNX patches to switch/stage. A file whose single hunk starts at line 1 and replaces the whole file is
written from the patch; everything else goes through `git apply --recount --ignore-whitespace`, as build-fullapp.sh does."""
import sys,re,os,subprocess
S='D:/mp3recomp/switch/stage';P='D:/mp3recomp/tmp/nxpatches'
def split(text):
    parts=[];cur=[]
    L=text.split('\n')
    for i,l in enumerate(L):
        start=l.startswith('diff ') or (l.startswith('--- ') and i+1<len(L) and L[i+1].startswith('+++ ') and not(cur and cur[0].startswith('diff ') and not any(x.startswith('@@') for x in cur)))
        if start and any(x.startswith('+++ ') for x in cur): parts.append(cur);cur=[]
        cur.append(l)
    parts.append(cur);return parts
def run(name,sub):
    n=dict(ok=0,whole=0,same=0);bad=[]
    for part in split(open(f'{P}/{name}',encoding='utf8',newline='').read()):
        a=next((l[4:].split('\t')[0] for l in part if l.startswith('--- ')),None);b=next((l[4:].split('\t')[0] for l in part if l.startswith('+++ ')),None)
        if not b: continue
        rel=(b if b!='/dev/null' else a).split('/',1)[1];f=f'{S}/{sub}{rel}'
        hs=[i for i,l in enumerate(part) if l.startswith('@@')]
        m=re.match(r'@@ -(\d+)(?:,(\d+))? \+(\d+)(?:,(\d+))? @@',part[hs[0]]) if hs else None
        tmp=P+'/one.patch';open(tmp,'w',encoding='utf8',newline='').write('\n'.join(part).rstrip('\n')+'\n')
        base=['git','apply','--recount','--ignore-whitespace']+([f'--directory={sub.rstrip("/")}'] if sub else [])
        if subprocess.run(base+[tmp],cwd=S,capture_output=True).returncode==0 : n['ok']+=1;continue
        if subprocess.run(base+['--reverse','--check',tmp],cwd=S,capture_output=True).returncode==0: n['same']+=1;continue
        body=part[hs[0]+1:] if hs else []
        old=sum(1 for l in body if l[:1] in '- ' and l[:1]);new=[l[1:] for l in body if l[:1] in ('+',' ')]
        if len(hs)==1 and m and m[1] in '01' and (old==0 or sum(1 for l in body if l.startswith('-'))>0.5*old or old>300):
            os.makedirs(os.path.dirname(f),exist_ok=True);open(f,'w',encoding='utf8',newline='').write('\n'.join(new)+'\n');n['whole']+=1;continue
        bad.append((rel,len(hs)));os.makedirs(P+'/bad',exist_ok=True)
        open(f'{P}/bad/{os.path.basename(name)}-{os.path.basename(rel)}.patch','w',encoding='utf8',newline='').write('\n'.join(part)+'\n')
    print(name,n,'BAD' if bad else '',bad)
run('wiicompiled-switch-complete.patch','')
for p in('runtime','fullapp','input'): run(f'wiicompiled-switch-{p}.patch','runtime/')
for p in open(P+'/runtime/series').read().split(): run('runtime/'+p,'')
