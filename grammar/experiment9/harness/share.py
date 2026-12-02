import re,subprocess,glob,sys,collections
ref,out=sys.argv[1],sys.argv[2]
tot=sh=0
for prog in ("wc","server"):
    H={}
    for f in sorted(glob.glob(f"{out}/intent_*_{prog}.intent")):
        o=subprocess.run([ref,"hash",f],capture_output=True,text=True).stdout
        H[f]=dict(re.findall(r"^(\S+)\s+logic (\w+)",o,re.M))
    c=collections.Counter(h for d in H.values() for h in set(d.values()))
    for d in H.values():
        tot+=len(d); sh+=sum(1 for h in d.values() if c[h]>=2)
print(f"{sh}/{tot} functions share a hash with another attempt ({100*sh/tot:.0f}%)")
