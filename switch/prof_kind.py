import re,collections,subprocess,bisect
log=open('D:/mp3recomp/tmp/nxlog_build3.txt',errors='replace').read()
part=log[log.rindex('[prof] begin final'):].split('\n')
C='C:/devkitPro/devkitA64/bin/aarch64-none-elf-'
S=[(int(l[:16],16),l[19:].strip()) for l in subprocess.run([C+'nm.exe','-nC','D:/mp3recomp/tmp/nxout/prime3_build3.elf'],capture_output=True,text=True,errors='replace').stdout.split('\n') if re.match('[0-9a-f]{16} [tTwW] [^$]',l)]
A=[a for a,_ in S]
def sym(o):
    i=bisect.bisect_right(A,o)-1
    return S[i][1] if i>=0 else '?'
def kind(s):
    if s.startswith('func_'): return 'game code'
    if 'InvokeDirectCpu' in s or 'InvokeFprGuarded' in s or 'PpcNonvol' in s: return 'call glue'
    if 'AbiRawCpuThunk' in s or 'AbiTrampoline' in s: return 'native call glue'
    if s.startswith('svcWait') or s.startswith('svcSleep'): return 'waiting'
    if re.search('GX|Gx|Fifo|FIFO|TexObj|aurora',s): return 'graphics runtime'
    if re.search('Ax|AX|Audio|DSP|Dsp|SDL',s): return 'audio runtime'
    if s.startswith('svc') or re.search('mutex|cond_|alloc|free|mem(cpy|set|move|cmp)|operator new|operator delete',s): return 'locks, heap, memcpy'
    return 'other runtime'
k=collections.Counter();o2=collections.Counter()
for l in part:
    if l.startswith('[p1]'):
        for m in re.finditer('([0-9a-f]+):([0-9a-f]+):([0-9a-f]+)',l[5:]):
            s=sym(int(m[1],16)*4);n=int(m[3],16);k[kind(s)]+=n
            if kind(s) in('other runtime','graphics runtime','locks, heap, memcpy'): o2[s[:90]]+=n
t=sum(k.values())
for a,b in k.most_common(): print('%5.1f%% %s'%(100*b/t,a))
print([ (a,round(100*b/t,2)) for a,b in o2.most_common(14)])
w=collections.Counter();n=0
for l in part:
    if l.startswith('[pc] '):
        n+=1;c=[sym(int(x,16)*4) for x in l[5:].split()]
        if any('WaitForTail' in x for x in c):
            j=max(i for i,x in enumerate(c) if 'WaitForTail' in x or 'GxWorker::Sync' in x)
            w[' < '.join(x[:60] for x in c[j+1:j+4])]+=1
print('wait stacks',sum(w.values()),'of',n)
for a,b in w.most_common(12): print('%5.1f%% %s'%(100*b/n,a))
