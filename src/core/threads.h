/* threads.h - thread pool, tasks, mutex, atomics and timing. Win32 implementation in threads_win32.c.
 * Keep this the only platform-specific dependency of the core. */
#ifndef THREADS_H
#define THREADS_H

#include "gfx_common.h"

uint32_t gfx_cpu_count(void);                 /* logical processors */
/* (leftovers) physical cores (gfx_cpu_count when unknown): a chain alone on a core runs about twice as fast as one
 * sharing it with an SMT sibling, so fewer chains than cores get min(chains, cores) / cores of a full machine */
uint32_t gfx_core_count(void);
double   gfx_now(void);                       /* monotonic seconds */
void     gfx_sleep_ms(uint32_t ms);

typedef struct gfx_pool gfx_pool;
/* threads = 0 -> max(1, cpu_count - 1) */
gfx_pool *gfx_pool_create(uint32_t threads);
void      gfx_pool_destroy(gfx_pool *P);      /* waits for queued tasks */
uint32_t  gfx_pool_threads(const gfx_pool *P);

/* fn(arg, index, worker) for every index in [0, count). Blocks until all are done. The calling thread helps.
 * If called from inside a pool worker (nested), runs sequentially on the caller (no deadlock).
 * worker is in [0, gfx_pool_threads(P)] (the caller uses the last id). Concurrent calls from threads outside the
 * pool are serialised per pool, so no two threads ever run fn with the same worker id at the same time; a loop on
 * P must therefore not wait for another pool whose workers call gfx_parallel_for(P). */
typedef void (*gfx_for_fn)(void *arg, uint32_t index, uint32_t worker);
void gfx_parallel_for(gfx_pool *P, uint32_t count, gfx_for_fn fn, void *arg);

/* asynchronous tasks */
typedef struct gfx_task gfx_task;
typedef void (*gfx_task_fn)(void *arg);
gfx_task *gfx_task_submit(gfx_pool *P, gfx_task_fn fn, void *arg);   /* NULL on failure */
bool      gfx_task_done(gfx_task *t);
void      gfx_task_wait(gfx_task *t);
void      gfx_task_release(gfx_task *t);   /* after done/wait */

typedef struct { void *opaque; } gfx_mutex;  /* SRWLOCK-sized */
void gfx_mutex_init(gfx_mutex *m);
void gfx_mutex_lock(gfx_mutex *m);
void gfx_mutex_unlock(gfx_mutex *m);

uint32_t gfx_atomic_inc_u32(volatile uint32_t *v);           /* returns the new value */
uint32_t gfx_atomic_add_u32(volatile uint32_t *v, uint32_t x);/* returns the new value */
uint32_t gfx_atomic_load_u32(const volatile uint32_t *v);
void     gfx_atomic_store_u32(volatile uint32_t *v, uint32_t x);
int      gfx_atomic_load_int(const volatile int *v);
void     gfx_atomic_store_int(volatile int *v, int x);

/* directory of the running executable (with trailing separator), for data/ and the GPU dll */
const char *gfx_exe_dir(void);

#endif
