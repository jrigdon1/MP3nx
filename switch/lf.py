import os,sys
n=0
for root,ds,fs in os.walk(sys.argv[1]):
    if '.git' in ds: ds.remove('.git')
    for f in fs:
        p=os.path.join(root,f);b=open(p,'rb').read()
        if b'\r\n' in b and b'\0' not in b[:8000]: open(p,'wb').write(b.replace(b'\r\n',b'\n'));n+=1
print(n,'files to LF in',sys.argv[1])
