import subprocess,sys,re,collections
O='/opt/homebrew/opt/llvm/bin/llvm-objdump'
for f in sys.argv[1:]:
    out=subprocess.run([O,'-d','--no-show-raw-insn',f],capture_output=True,text=True).stdout.splitlines()
    pat=collections.Counter(); n=0; x18=0; other=0
    for i,l in enumerate(out):
        if 'x18' in l or 'w18' in l: x18+=1
        m=re.search(r'mrs\s+(x\d+), TPIDR_EL0',l,re.I)
        if not m: continue
        n+=1; r=m.group(1)
        for k in range(1,12):
            if i+k>=len(out): break
            t=out[i+k].split('\t')[-1] if '\t' in out[i+k] else out[i+k]
            t=out[i+k].split(':',1)[-1].strip()
            if re.search(r'\[%s(,|\])'%r,t):
                pat[re.sub(r'\b[xw]\d+\b','R',t)]+=1; break
            if re.match(r'\S+\s+%s,'%r,t) or t.startswith('b') or t.startswith('ret'):
                pat['OTHER: '+re.sub(r'\b[xw]\d+\b','R',t)]+=1; break
    print(f.split('/')[-1], 'mrs tpidr_el0:',n,'x18 refs:',x18, dict(pat.most_common(8)))
