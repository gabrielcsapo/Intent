#include <stdio.h>
#include <stdlib.h>
static void ms(long*a,long*t,long n){ if(n<2)return; long h=n/2; ms(a,t,h); ms(a+h,t,n-h); long i=0,j=h,k=0; while(i<h&&j<n) t[k++]=a[i]<=a[j]?a[i++]:a[j++]; while(i<h)t[k++]=a[i++]; while(j<n)t[k++]=a[j++]; for(k=0;k<n;k++)a[k]=t[k]; }
int main(){ long n=100000,*a=malloc(n*8),*t=malloc(n*8); for(long i=0;i<n;i++)a[i]=(i*7919+13)%100003; ms(a,t,n); printf("%ld\n",a[n-1]); }
