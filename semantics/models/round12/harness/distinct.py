"""Distinct logic hashes and distinct fmt texts across the attempts, per program."""
import re, subprocess, glob, sys, collections, os
ref, out = sys.argv[1], sys.argv[2]
for prog in ("wc", "server"):
    fs = sorted(glob.glob(f"{out}/intent_*_{prog}.intent"))
    hs = collections.Counter(); inform = 0; nf = 0
    for f in fs:
        o = subprocess.run([ref, "hash", f], capture_output=True, text=True).stdout
        d = dict(re.findall(r"^(\S+)\s+logic (\w+)", o, re.M)); nf += len(d)
        for h in set(d.values()): hs[h] += 1
        t = subprocess.run([ref, "fmt", f], capture_output=True, text=True).stdout
        inform += t == open(f).read()
    print(f"{prog}: {len(fs)} attempts, {nf} functions, {len(hs)} distinct logic hashes, {sum(1 for c in hs.values() if c >= 2)} shared by 2+ attempts, {sum(1 for c in hs.values() if c == len(fs))} by all; files already in fmt form: {inform}/{len(fs)}")
