import re,subprocess,glob,sys,collections
ref,out=sys.argv[1],sys.argv[2]
for prog in ("wc","server","all"):
    progs=("wc","server") if prog=="all" else (prog,)
    tot=sh=allf=0; distinct=set()
    for p in progs:
        H={}
        for f in sorted(glob.glob(f"{out}/intent_*_{p}.intent")):
            o=subprocess.run([ref,"hash",f],capture_output=True,text=True).stdout
            H[f]=dict(re.findall(r"^(\S+)\s+logic (\w+)",o,re.M))
        c=collections.Counter(h for d in H.values() for h in set(d.values()))
        for d in H.values():
            tot+=len(d); sh+=sum(1 for h in d.values() if c[h]>=2); allf+=sum(1 for h in d.values() if c[h]==4)
            distinct|=set(d.values())
    print(f"{prog:7} share {sh}/{tot} ({100*sh/tot:.0f}%)  same-in-all-4 fns {allf}  distinct {len(distinct)}")
