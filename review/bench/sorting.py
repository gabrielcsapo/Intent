import sys, time
sys.setrecursionlimit(100000)
def merge(a,b):
    out=[]; i=j=0
    while i<len(a) and j<len(b):
        if a[i]<=b[j]: out.append(a[i]); i+=1
        else: out.append(b[j]); j+=1
    out.extend(a[i:]); out.extend(b[j:]); return out
def sort(xs):
    if len(xs)<=1: return xs
    h=len(xs)//2; return merge(sort(xs[:h]),sort(xs[h:]))
xs=[(i*7919+13)%100003 for i in range(100000)]
t=time.time(); s=sort(xs); print(len(s), s==sorted(s), int((time.time()-t)*1000))
