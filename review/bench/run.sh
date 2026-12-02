#!/bin/sh
# Reproduce the review's timings. Copy intent/ to a scratch folder first (the shared folder can't execute),
# build grammar/ref and the prototype, then run from intent/review/bench.
# Inputs: words.txt (1.5M words, 7.5 MB) and w20000.txt (first ~20,000 words) are made by gen_words.py.
R=../../grammar/ref/intent-ref; P=../../intent; M="python3 ../dx/meas.py --cap 2500"
python3 gen_words.py; head -c 8000000 /dev/urandom | base64 -w 76 | tr '+/' '  ' > text8.txt
for c in fib loop sorting; do clang -O2 -o $c.c.bin $c.c; done
$P build pfib.intent fib -o pfib.native --no-memo; $P build ploop.intent total -o ploop.native --no-memo
echo fib30; sh best.sh 3 ./fib.c.bin 30; sh best.sh 3 python3 fib.py 30; sh best.sh 3 $R run fib.intent 30; sh best.sh 3 ./pfib.native 30
echo collatz; sh best.sh 3 ./loop.c.bin 300000; sh best.sh 3 python3 loop.py; sh best.sh 3 $R run loop.intent; sh best.sh 3 ./ploop.native 1 0
echo sort; $M ./sorting.c.bin; $M python3 sorting.py; $M $R run ../../examples/real/sorting.intent
echo wc; $M wc text8.txt; $M python3 wc.py text8.txt; $M $R run ../../examples/real/wc.intent text8.txt
echo text-fold; $M python3 strbuild.py; sed 's/200000/10000/' strbuild.intent > sb10k.intent; $M $R run sb10k.intent
echo freq; $M python3 freq.py w20000.txt; $M $R run freq.intent w20000.txt; $M python3 freq.py words.txt; $M $R run freq.intent words.txt
