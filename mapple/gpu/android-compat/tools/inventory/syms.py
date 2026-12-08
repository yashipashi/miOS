import subprocess, sys, os, re, collections
V=sys.argv[1]; R='/opt/homebrew/opt/llvm/bin/llvm-readelf'
libs=sys.argv[2:]
defs={}; und=collections.defaultdict(set)
for p in libs:
    out=subprocess.run([R,'--dyn-syms','-W',os.path.join(V,p)],capture_output=True,text=True).stdout
    for l in out.splitlines():
        f=l.split()
        if len(f)<8 or not f[0].endswith(':'): continue
        name=f[7]; ndx=f[6]; typ=f[3]; bind=f[4]
        base=name.split('@')[0]
        if ndx=='UND':
            if base: und[name].add(os.path.basename(p))
        elif bind in('GLOBAL','WEAK'):
            defs.setdefault(base,os.path.basename(p))
ext={n:u for n,u in und.items() if n.split('@')[0] not in defs}
for n in sorted(ext): print(n, ','.join(sorted(ext[n])))
