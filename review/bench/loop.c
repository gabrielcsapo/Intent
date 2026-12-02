#include <stdio.h>
#include <stdlib.h>
int main(int c,char**v){ long N=c>1?atol(v[1]):300000; long t=0; for(long i=1;i<N;i++){ long n=i,s=0; while(n!=1){ n = (n%2==0)? n/2 : 3*n+1; s++; } t+=s; } printf("%ld\n",t); }
