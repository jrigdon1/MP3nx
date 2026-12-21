# dups.py: functions defined by more than one object of the Switch runtime build (the linker would pick one silently)
import subprocess,collections,re,glob
obs=re.findall(r'^build (o/\S+): ',open('D:/mp3recomp/tmp/nxrt/build.ninja').read(),re.M)
d=collections.defaultdict(set)
for i in range(0,len(obs),150):
    r=subprocess.run(['C:/devkitPro/devkitA64/bin/aarch64-none-elf-nm.exe','-A','--defined-only',*obs[i:i+150]],cwd='D:/mp3recomp/tmp/nxrt',capture_output=True,text=True,errors='replace').stdout
    for l in r.split('\n'):
        m=re.match(r'(.*?):[0-9a-f]+ [TDBR] (\S+)',l)
        if m:d[m[2]].add(m[1])
x=collections.Counter(tuple(sorted(v)) for v in d.values() if len(v)>1)
for k,v in x.most_common(40):print(v,k)
print('pairs',len(x))
