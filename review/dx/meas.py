import subprocess, sys, time, os
# usage: meas.py [--cap MB] cmd... ; wall time, peak RSS (polled), kills above cap
cap=3000
a=sys.argv[1:]
if a[0]=='--cap': cap=int(a[1]); a=a[2:]
t=time.time(); p=subprocess.Popen(a, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
peak=0; killed=False
while p.poll() is None:
    try:
        for l in open(f'/proc/{p.pid}/status'):
            if l.startswith('VmRSS'): peak=max(peak,int(l.split()[1])//1024)
    except Exception: pass
    if peak>cap: p.kill(); killed=True; break
    time.sleep(0.005)
p.wait(); dt=time.time()-t
err=p.stderr.read().decode()[:160].strip()
print(f"{dt:.3f}s peak={peak}MB exit={p.returncode}{' KILLED>cap' if killed else ''} {err}")
