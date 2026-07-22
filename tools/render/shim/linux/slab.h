#pragma once
#include <stdlib.h>
#define GFP_KERNEL 0
static inline void *kzalloc(unsigned long n,int f){(void)f;return calloc(1,n);}
static inline void *kmalloc_array(unsigned long n,unsigned long s,int f){(void)f;return malloc(n*s);}
static inline void *kcalloc(unsigned long n,unsigned long s,int f){(void)f;return calloc(n,s);}
static inline void *kvmalloc(unsigned long n,int f){(void)f;return malloc(n);}
static inline void *kvmalloc_array(unsigned long n,unsigned long s,int f){(void)f;return malloc(n*s);}
static inline void *kvzalloc(unsigned long n,int f){(void)f;return calloc(1,n);}
static inline void *kvcalloc(unsigned long n,unsigned long s,int f){(void)f;return calloc(n,s);}
static inline void kfree(void *p){free(p);}
static inline void kvfree(void *p){free(p);}
