import os, random, subprocess, sys, glob, hashlib
# Mutation fuzzer for check/fmt/hash. Usage: INTENT_ROOT=<repo> python3 -I fuzz.py <intent-ref built with ASan+UBSan> [seed] [iterations]
# Writes one crash_<command>_<id>.intent per distinct failure next to this file.
random.seed(int(sys.argv[2]) if len(sys.argv)>2 else 1)
ROOT=os.environ.get('INTENT_ROOT','.')
tool=sys.argv[1]; out=os.path.dirname(os.path.abspath(__file__))
src=[open(f).read() for f in glob.glob(ROOT+'/examples/real/*.intent')+glob.glob(ROOT+'/grammar/ref/lib/*.intent')+glob.glob(ROOT+'/semantics/rules/*.intent')]
toks=['(',')','[',']','{','}','"','\\','->','=','==','++','..','..<','do','end','match','case','fn','let','try','if','then','else','for','fold','in','-','0','9223372036854775807','-9223372036854775808','x','_','..rest','\n','  ','is','with','uses','requires','ensures','decreases','forall','law','"{','}"','"\\{','99999999999999999999']
crash={}
N=int(sys.argv[3]) if len(sys.argv)>3 else 2000
for it in range(N):
    s=random.choice(src)
    for _ in range(random.randint(1,4)):
        k=random.random(); i=random.randrange(len(s)+1)
        if k<0.3: s=s[:i]+random.choice(toks)+s[i:]
        elif k<0.6: j=min(len(s),i+random.randint(1,20)); s=s[:i]+s[j:]
        elif k<0.8:
            j=random.randrange(len(s)+1); a,b=sorted((i,j)); b=min(b,a+200); s=s[:i]+s[a:b]+s[i:]
        else:
            lines=s.split('\n'); random.shuffle(lines[:]) ; l=random.randrange(len(lines)); lines.insert(random.randrange(len(lines)+1), lines[l]); s='\n'.join(lines)
    p=os.path.join(out,'cur%s.intent'%(sys.argv[2] if len(sys.argv)>2 else ''))
    open(p,'w').write(s)
    for cmd in (['check'],['fmt'],['hash']):
        try:
            r=subprocess.run([tool]+cmd+[p],capture_output=True,timeout=10,env=dict(os.environ,ASAN_OPTIONS='detect_leaks=0'))
            bad = r.returncode<0 or r.returncode>=128 or b'AddressSanitizer' in r.stderr or b'runtime error:' in r.stderr and b'.c:' in r.stderr
            why = r.stderr.decode(errors='replace')[-300:]
        except subprocess.TimeoutExpired:
            bad=True; why='TIMEOUT'
        if bad:
            key=(cmd[0], why.split('\n')[0][:80] if 'Sanitizer' not in why else why[why.find('SUMMARY'):][:120])
            if key not in crash:
                crash[key]=hashlib.md5(s.encode()).hexdigest()[:8]
                open(os.path.join(out,'crash_%s_%s.intent'%(cmd[0],crash[key])),'w').write(s)
                print('CRASH',cmd[0],r.returncode if why!='TIMEOUT' else 'T',repr(why[-200:]),flush=True)
print('done',N,'iterations,',len(crash),'distinct crashes')
