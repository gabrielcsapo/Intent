import heapq
W=H=300
def w(n): return (n*7919+13)%9+1
dist={0:0};h=[(0,0)]
while h:
    c,n=heapq.heappop(h)
    if dist.get(n,c)<c: continue
    x,y=n%W,n//W
    for m in ([n-1] if x>0 else [])+([n+1] if x+1<W else [])+([n-W] if y>0 else [])+([n+W] if y+1<H else []):
        cc=c+w(m)
        if cc<dist.get(m,1<<60): dist[m]=cc; heapq.heappush(h,(cc,m))
print("shortest:",dist[W*H-1])
