import sys
d=open(sys.argv[1],'rb').read(); print(d.count(b'\n'), len(d.split()), len(d), sys.argv[1])
