import subprocess,sys,re,collections
O='/opt/homebrew/opt/llvm/bin/llvm-objdump'
for f in sys.argv[1:]:
    out=subprocess.run([O,'-d','--no-show-raw-insn',f],capture_output=True,text=True).stdout.splitlines()
    res=collections.Counter()
    for i,l in enumerate(out):
        if not re.search(r'\bbl?\s+0x[0-9a-f]+ <(ioctl|open|__open_2|mmap|openat|socket|connect)(@plt)?>',l): continue
        fn=re.search(r'<(\w+)',l).group(1)
        req='?'; regs={}
        for k in range(1,25):
            t=out[i-k].split(':',1)[-1].strip() if i-k>=0 else ''
            m=re.match(r'(mov|movz|movk|orr)\s+[wx]1, (?:[wx]zr, )?#(0x[0-9a-f]+|\d+)(?:, lsl #(\d+))?',t)
            if m:
                v=int(m.group(2),0)<<int(m.group(3) or 0)
                if m.group(1)=='movk': regs["k"]=regs.get("k",0)|v; continue
                else: regs['b']=v; break
            if re.match(r'(adrp|add|ldr)\s+x1,',t) and fn!='ioctl': regs['s']=t;break
            if re.match(r'\w+\s+[wx]1,',t): regs['x']=t; break
        if 'b' in regs: req=hex(regs['b']|regs.get('k',0))
        elif 'x' in regs: req='dyn:'+regs['x']
        elif 's' in regs: req='str'
        res[(fn,req)]+=1
    print('==',f.split('/')[-1]); [print(' ',k,v) for k,v in sorted(res.items())]
