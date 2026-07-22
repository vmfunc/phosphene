#pragma once
#include <string.h>
static inline int sysfs_streq(const char *a, const char *b){return !strcmp(a,b);}
static inline long strscpy(char *d,const char *s,unsigned long n){unsigned long i=0;for(;i+1<n&&s[i];i++)d[i]=s[i];if(n)d[i]=0;return i;}
