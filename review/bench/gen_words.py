import random; random.seed(1)
ws=['the','a','of','to','and','in','intent','graph','hash','node','law','module','effect','list','text']+['w%d'%i for i in range(3000)]
out=[random.choice(ws[:15]) if random.random()<0.6 else random.choice(ws) for i in range(1500000)]
s=' '.join(out); open('words.txt','w').write(s); open('w20000.txt','w').write(s[:100000])
