import subprocess, sys, os, re
V=sys.argv[1]
R='/opt/homebrew/opt/llvm/bin/llvm-readelf'
search=['hw/mt6855','hw','egl/mt6855','egl','mt6855','.']
def find(n):
    for d in search:
        p=os.path.join(V,d,n)
        if os.path.exists(p): return os.path.join(d,n)
    return None
def needed(p):
    out=subprocess.run([R,'-d',os.path.join(V,p)],capture_output=True,text=True).stdout
    return re.findall(r'NEEDED\)\s+Shared library: \[(.+?)\]',out)
roots=sys.argv[2:]
seen={}; q=list(roots)
while q:
    n=q.pop(0)
    if n in seen: continue
    p=find(n); seen[n]=p
    if not p: continue
    for d in needed(p):
        q.append(d)
for n,p in seen.items():
    print(n, p or 'NOT-IN-VENDOR', ' '.join(needed(p)) if p else '')
