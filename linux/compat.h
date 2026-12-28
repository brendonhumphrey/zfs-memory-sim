#ifndef COMPAT_H
#define COMPAT_H
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include <sys/types.h>
#include <sys/cdefs.h>
#include <sys/param.h>
#include <sys/time.h>
#include <sys/random.h>
#include <sys/syscall.h>
#include <linux/futex.h>
#include <time.h>
#include <sched.h>
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <errno.h>
#include <unistd.h>
#include <limits.h>
typedef int boolean_t;
typedef int kern_return_t;
typedef uintptr_t vm_offset_t, vm_address_t;
typedef size_t vm_size_t;
typedef void *vm_map_t;
#define KERN_SUCCESS 0
#define KERN_FAILURE 5
#ifndef TRUE
#define TRUE 1
#define FALSE 0
#endif
#ifndef __unused
#define __unused __attribute__((unused))
#endif
typedef struct { pthread_mutex_t *x; } os_dummy_t;
/* 4-byte futex lock, the size of os_unfair_lock */
typedef struct { uint32_t v; } os_unfair_lock;
#define OS_UNFAIR_LOCK_INIT ((os_unfair_lock){0})
static inline long fx(uint32_t *a,int op,uint32_t v,const struct timespec *t){return syscall(SYS_futex,a,op|FUTEX_PRIVATE_FLAG,v,t,NULL,0);}
static inline int os_unfair_lock_trylock(os_unfair_lock *l){uint32_t z=0;return __atomic_compare_exchange_n(&l->v,&z,1,0,__ATOMIC_ACQUIRE,__ATOMIC_RELAXED);}
static inline void os_unfair_lock_lock(os_unfair_lock *l){
 if(os_unfair_lock_trylock(l))return;
 while(__atomic_exchange_n(&l->v,2,__ATOMIC_ACQUIRE)!=0)fx(&l->v,FUTEX_WAIT,2,NULL);}
static inline void os_unfair_lock_unlock(os_unfair_lock *l){if(__atomic_exchange_n(&l->v,0,__ATOMIC_RELEASE)==2)fx(&l->v,FUTEX_WAKE,1,NULL);}
#define OS_SYNC_WAKE_BY_ADDRESS_NONE 0
#define OS_SYNC_WAIT_ON_ADDRESS_NONE 0
#define OS_CLOCK_MACH_ABSOLUTE_TIME 0
#define os_sync_wake_by_address_all(a,s,f) fx((uint32_t*)(a),FUTEX_WAKE,INT_MAX,NULL)
#define os_sync_wake_by_address_any(a,s,f) fx((uint32_t*)(a),FUTEX_WAKE,1,NULL)
#define os_sync_wait_on_address(a,v,s,f) fx((uint32_t*)(a),FUTEX_WAIT,v,NULL)
static inline int os_sync_wait_on_address_with_timeout(void*a,uint32_t v,size_t s,int f,int c,uint64_t ns){struct timespec t={ns/1000000000,ns%1000000000};return fx(a,FUTEX_WAIT,v,&t);}
#define CLOCK_UPTIME_RAW CLOCK_MONOTONIC
static inline uint64_t clock_gettime_nsec_np(int c){struct timespec t;clock_gettime(c,&t);return t.tv_sec*1000000000ULL+t.tv_nsec;}
#define __c11_atomic_compare_exchange_strong(p,e,d,s,f) atomic_compare_exchange_strong_explicit((p),(e),(d),(s),(f))
#define __c11_atomic_store(p,v,o) __atomic_store_n((p),(v),(o))
#define __c11_atomic_load(p,o) __atomic_load_n((p),(o))
static inline void arc4random_buf(void*p,size_t n){getrandom(p,n,0);}
static inline uint32_t arc4random_uniform(uint32_t n){uint32_t r;arc4random_buf(&r,4);return r%n;}
static inline int flsll(long long v){return v?64-__builtin_clzll(v):0;}
static inline size_t compat_strlcpy(char*d,const char*s,size_t n){size_t l=strlen(s);if(n){size_t c=l<n-1?l:n-1;memcpy(d,s,c);d[c]=0;}return l;}
#define __sync_swap(p,v) __atomic_exchange_n((p),(v),__ATOMIC_SEQ_CST)
#define __c11_atomic_fetch_or(p,v,o) atomic_fetch_or_explicit((p),(v),(o))
#include <stdatomic.h>
#define strlcpy compat_strlcpy
#define getprogname() program_invocation_short_name
static inline int pthread_cond_timedwait_relative_np(pthread_cond_t*c,pthread_mutex_t*m,struct timespec*r){struct timespec t;clock_gettime(CLOCK_REALTIME,&t);t.tv_sec+=r->tv_sec;t.tv_nsec+=r->tv_nsec;if(t.tv_nsec>=1000000000){t.tv_sec++;t.tv_nsec-=1000000000;}return pthread_cond_timedwait(c,m,&t);}
static inline int pthread_cpu_number_np(size_t*c){*c=sched_getcpu();return 0;}
static inline int sysctlbyname(const char*n,void*o,size_t*l,void*x,size_t y){*(int*)o=sysconf(_SC_NPROCESSORS_ONLN);return 0;}
#ifndef __maybe_unused
#define __maybe_unused __attribute__((unused))
#endif
#endif
