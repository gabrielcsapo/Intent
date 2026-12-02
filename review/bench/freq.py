import sys
c={}
for w in open(sys.argv[1]).read().lower().split(): c[w]=c.get(w,0)+1
for k in sorted(c)[:10]: print(c[k],k)
