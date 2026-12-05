/* threads_win32.c - Win32 implementation of threads.h: thread pool with a FIFO queue, gfx_parallel_for,
 * asynchronous tasks, SRWLOCK mutex, Interlocked atomics, QueryPerformanceCounter timing and the executable
 * directory. Part of the Multi-Galois Field Explorer (MGFE). See docs/SPEC.md 8.5: parallelism is across solar
 * systems, so the typical job is a gfx_parallel_for over many independent chains of wildly different length
 * (blocked after 6 rounds next to a 100,470-round loop). The scheduler is built for that, and it also handles
 * millions of trivial indices without drowning in atomic operations.
 *
 * Pool
 *   gfx_pool_create starts N workers (_beginthreadex). They sleep on one CONDITION_VARIABLE bound to the pool's
 *   SRWLOCK and take items from an intrusive, doubly linked FIFO queue protected by that lock. Item kinds:
 *     TASK  one gfx_task (heap), run once by one thread;
 *     FOR   one gfx_parallel_for job. It lives on the caller's stack and stays queued until `want` workers have
 *           attached to it as helpers, until a helper finds all indices claimed, or until the caller removes it.
 *   gfx_pool_destroy sets `shutdown`; workers drain the queue and exit when it is empty; then they are joined.
 *
 * gfx_parallel_for
 *   Claiming: indices come from an atomic 64-bit counter (InterlockedExchangeAdd64; it may run past `count`,
 *     which cannot overflow in 64 bits). Each participant sizes its own chunks: the size doubles while a chunk
 *     finishes in under ~50 us and halves when one takes over ~200 us; it never exceeds 4096 nor 1/(2*participants)
 *     of the indices still unclaimed (guided self-scheduling). Long chains are therefore handed out one at a
 *     time, while 10^7 trivial indices cost only a few thousand atomic operations.
 *   Completion and lifetime: J.active counts the participants inside the job: 1 for the caller plus one per
 *     attached helper. A helper attaches only under the pool lock while the job is still queued, and the caller
 *     unlinks the job under that lock before it drops its own count, so no helper can attach after that drop.
 *     Every participant leaves with InterlockedDecrement. Exactly one decrement reaches 0: either the caller's
 *     (every helper has left: nothing to wait for) or the last helper's, which then sets the job's event that
 *     the caller is blocked on. A helper never touches the job after its decrement, so the caller's stack frame
 *     may disappear right after. Interlocked operations are full barriers, so everything fn wrote on any helper
 *     is visible to the caller when gfx_parallel_for returns.
 *   Helpers still queued when the caller has finished are removed and never waited for: the caller does the
 *     whole loop alone if every worker is busy elsewhere.
 *   Nested call from a worker of the same pool (thread-local flag): runs sequentially inline on that worker
 *     with the worker's own id. That id is unique among the pool's threads, so per-worker scratch indexed by
 *     the worker id stays race-free even when several workers run nested loops at the same time. A call from a
 *     worker of a different pool is an ordinary external call (deadlock-free: callers only ever wait for
 *     helpers that are already running items of their own job, and those helpers wait only on newer jobs).
 *   Outside callers (threads that are not workers of P) all use the id nthreads, so they are serialised per pool
 *     with the SRWLOCK `outside`: a second outside caller waits until the first one's loop has finished, and the
 *     caller id stays unique. A nested call from fn on the thread that currently holds `outside` (recorded in
 *     outside_owner) runs inline with that id instead of waiting for itself. Consequence: a loop on pool P must
 *     not wait for a loop on another pool whose workers call gfx_parallel_for(P) (the two would wait for each
 *     other); no caller in MGFE nests pools that way (batch_run_cpu and the benchmark use private pools).
 *
 * Tasks: heap objects with a done flag, a manual-reset event and a reference count (one reference for the
 *   runner, one for the handle), so completion and gfx_task_release may happen in either order.
 *   gfx_task_wait on a task that has not started yet unlinks it and runs it on the waiting thread: no waiting
 *   for busy workers, and no deadlock when a worker waits for a task queued behind it.
 */
#include "threads.h"

#include <windows.h>
#include <process.h>
#include <intrin.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* ============================================================================================================ */
/* internal atomic loads (stores and read-modify-write operations use Interlocked*, which are full barriers)     */
/* ============================================================================================================ */

static __forceinline LONG ld_acquire32(const volatile LONG *p)
{
#if defined(_M_X64) || defined(_M_IX86)
    LONG v = *p;           /* aligned 32-bit load: atomic; x86-TSO never moves later loads/stores before it */
    _ReadWriteBarrier();   /* ...and neither may the compiler (independent of /volatile:ms or /volatile:iso) */
    return v;
#else
    return ReadAcquire(p);
#endif
}

static __forceinline LONG64 ld_acquire64(const volatile LONG64 *p)
{
#if defined(_M_X64)
    LONG64 v = *p;
    _ReadWriteBarrier();
    return v;
#elif defined(_M_IX86)
    return InterlockedCompareExchange64((volatile LONG64 *)p, 0, 0);   /* x86-32 has no plain atomic 64-bit load */
#else
    return ReadAcquire64(p);
#endif
}

/* ============================================================================================================ */
/* system information and timing                                                                                */
/* ============================================================================================================ */

uint32_t gfx_cpu_count(void)
{
    DWORD n = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if (n == 0) {
        SYSTEM_INFO si;
        GetSystemInfo(&si);
        n = si.dwNumberOfProcessors;
    }
    return n ? (uint32_t)n : 1u;
}

uint32_t gfx_core_count(void)
{
    static volatile LONG cached = 0;
    DWORD len = 0, off = 0;
    uint32_t cores = 0, cpus;
    unsigned char *buf;
    if (cached > 0) return (uint32_t)cached;
    cpus = gfx_cpu_count();
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &len) && GetLastError() == ERROR_INSUFFICIENT_BUFFER &&
        len > 0 && (buf = (unsigned char *)malloc(len)) != NULL) {
        if (GetLogicalProcessorInformationEx(RelationProcessorCore, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf, &len))
            while (off + sizeof(LOGICAL_PROCESSOR_RELATIONSHIP) + sizeof(DWORD) <= len) {
                const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *e = (const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(buf + off);
                if (e->Size == 0) break;
                if (e->Relationship == RelationProcessorCore) cores++;
                off += e->Size;
            }
        free(buf);
    }
    if (cores == 0 || cores > cpus) cores = cpus;
    InterlockedExchange(&cached, (LONG)cores);
    return cores;
}

double gfx_now(void)
{
    LARGE_INTEGER c, f;
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);   /* fixed at boot; reading it is a cheap user-mode call */
    /* split into whole seconds and remainder so no precision is lost when the counter is large */
    return (double)(c.QuadPart / f.QuadPart) + (double)(c.QuadPart % f.QuadPart) / (double)f.QuadPart;
}

void gfx_sleep_ms(uint32_t ms)
{
    /* Sleep(INFINITE) would never return; the scheduler tick (often 1 to 15.6 ms) limits the precision */
    Sleep(ms == INFINITE ? INFINITE - 1u : (DWORD)ms);
}

/* ============================================================================================================ */
/* pool data structures                                                                                         */
/* ============================================================================================================ */

enum { ITEM_TASK = 1, ITEM_FOR = 2 };

typedef struct pool_item {
    struct pool_item *prev, *next;   /* FIFO links (pool lock) */
    int kind;                        /* ITEM_TASK or ITEM_FOR */
    int queued;                      /* 1 while linked into the queue (pool lock) */
} pool_item;

typedef struct {
    gfx_pool *pool;
    uint32_t id;
} worker_arg;

struct gfx_pool {
    SRWLOCK lock;
    CONDITION_VARIABLE wake;         /* workers sleep here until an item is queued or shutdown is set */
    pool_item *head, *tail;          /* FIFO queue (lock) */
    int shutdown;                    /* lock */
    uint32_t nthreads;               /* workers running; immutable after gfx_pool_create */
    HANDLE *threads;
    worker_arg *args;
    SRWLOCK outside;                 /* held by the one outside caller of gfx_parallel_for (caller id nthreads) */
    volatile LONG outside_owner;     /* thread id of that caller, 0 if none (written under `outside`) */
};

struct gfx_task {
    pool_item item;                  /* first member: queue items are cast back to their container */
    gfx_pool *pool;
    gfx_task_fn fn;
    void *arg;
    volatile LONG done;
    volatile LONG refs;              /* 2 at submit: the runner's reference and the handle's */
    HANDLE event;                    /* manual reset, set right after done */
};

/* One gfx_parallel_for call; lives on the caller's stack (8-byte alignment of the LONG64 fields is guaranteed
 * on x64, the only target of build.bat). */
typedef struct {
    pool_item item;                  /* first member */
    gfx_for_fn fn;
    void *arg;
    LONG64 count;
    LONG64 div;                      /* chunk cap = unclaimed / div, div = 2 * participants */
    LONG64 target;                   /* chunk duration goal in QPC ticks */
    volatile LONG64 next;            /* next unclaimed index; may run past count */
    volatile LONG active;            /* participants inside the job: the caller + attached helpers */
    uint32_t want;                   /* helpers wanted (pool lock) */
    uint32_t taken;                  /* helpers attached so far (pool lock) */
    HANDLE done;                     /* auto reset; set by the last helper to leave when the caller left first */
} pf_job;

#define PF_TARGET_DIV  20000         /* chunk goal = 1/20000 s = 50 us */
#define PF_MAX_CHUNK   4096          /* bounds the damage when the cost per index jumps within one job */

#define POOL_MAX_THREADS 1024u
#if defined(_WIN64)
#define WORKER_STACK_RESERVE (4u << 20)   /* address space only; pages are committed on demand */
#else
#define WORKER_STACK_RESERVE (1u << 20)
#endif

static __declspec(thread) gfx_pool *tls_pool;     /* the pool this thread is a worker of, or NULL */
static __declspec(thread) uint32_t tls_worker;    /* this worker's id in tls_pool */

/* ---------- queue (pool lock held) ---------- */

static void queue_push(gfx_pool *P, pool_item *it)
{
    it->next = NULL;
    it->prev = P->tail;
    if (P->tail) P->tail->next = it;
    else P->head = it;
    P->tail = it;
    it->queued = 1;
}

static void queue_unlink(gfx_pool *P, pool_item *it)
{
    if (it->prev) it->prev->next = it->next;
    else P->head = it->next;
    if (it->next) it->next->prev = it->prev;
    else P->tail = it->prev;
    it->prev = it->next = NULL;
    it->queued = 0;
}

/* ---------- tasks ---------- */

static void task_unref(gfx_task *t)
{
    if (InterlockedDecrement(&t->refs) == 0) {
        CloseHandle(t->event);
        free(t);
    }
}

/* run a task that has been unlinked from the queue; consumes the runner's reference */
static void task_run(gfx_task *t)
{
    t->fn(t->arg);
    InterlockedExchange(&t->done, 1);
    SetEvent(t->event);
    task_unref(t);
}

/* ---------- parallel_for ---------- */

static void pf_sequential(uint32_t count, gfx_for_fn fn, void *arg, uint32_t worker)
{
    uint32_t i;
    for (i = 0; i < count; ++i) fn(arg, i, worker);
}

/* Claim and run chunks until every index is claimed. Called by the caller and by each helper. */
static void pf_work(pf_job *J, uint32_t worker)
{
    const LONG64 count = J->count;
    LONG64 chunk = 1;   /* this participant's current chunk size (adapted to the measured cost per index) */

    for (;;) {
        LONG64 cur = ld_acquire64(&J->next);   /* possibly stale, never too large: only sizes the chunk */
        LONG64 cap, c, start, end, i, dt;
        LARGE_INTEGER t0, t1;

        if (cur >= count) break;
        cap = (count - cur) / J->div;           /* guided: keep enough unclaimed work for the others */
        c = chunk;
        if (c > cap) c = cap > 1 ? cap : 1;
        start = InterlockedExchangeAdd64(&J->next, c);   /* the authoritative claim */
        if (start >= count) break;
        end = start + c < count ? start + c : count;

        QueryPerformanceCounter(&t0);
        for (i = start; i < end; ++i) J->fn(J->arg, (uint32_t)i, worker);
        QueryPerformanceCounter(&t1);

        dt = t1.QuadPart - t0.QuadPart;
        if (dt < J->target) {
            if (chunk < PF_MAX_CHUNK) chunk <<= 1;          /* cheap indices: claim more at once */
        } else if (dt > 4 * J->target && chunk > 1) {
            chunk >>= 1;                                    /* expensive indices: claim fewer */
        }
    }
}

/* ---------- workers ---------- */

static unsigned __stdcall worker_main(void *param)
{
    worker_arg *wa = (worker_arg *)param;
    gfx_pool *P = wa->pool;
    const uint32_t id = wa->id;

    tls_pool = P;
    tls_worker = id;

    AcquireSRWLockExclusive(&P->lock);
    for (;;) {
        pool_item *it = P->head;
        if (!it) {
            if (P->shutdown) break;   /* queue drained: leave */
            SleepConditionVariableSRW(&P->wake, &P->lock, INFINITE, 0);
            continue;
        }
        if (it->kind == ITEM_FOR) {
            pf_job *J = (pf_job *)it;
            /* Attach. The job is alive: it is still queued, so its caller has not dropped its own count yet
             * (the caller unlinks the job under this lock before doing so). */
            InterlockedIncrement(&J->active);
            if (++J->taken >= J->want) queue_unlink(P, it);
            ReleaseSRWLockExclusive(&P->lock);

            pf_work(J, id);

            AcquireSRWLockExclusive(&P->lock);
            if (it->queued) queue_unlink(P, it);   /* every index is claimed: nobody else needs to join */
            if (InterlockedDecrement(&J->active) == 0)
                SetEvent(J->done);                 /* the caller left first and is blocked on the event */
            /* J must not be touched from here on: the caller may already have returned */
        } else {
            gfx_task *t = (gfx_task *)it;
            queue_unlink(P, it);
            ReleaseSRWLockExclusive(&P->lock);
            task_run(t);
            AcquireSRWLockExclusive(&P->lock);
        }
    }
    ReleaseSRWLockExclusive(&P->lock);

    tls_pool = NULL;
    return 0;
}

typedef HRESULT (WINAPI *set_thread_description_fn)(HANDLE, PCWSTR);

/* Thread name for debuggers (Windows 10 1607+, looked up at run time) and, on machines with more than one
 * processor group (> 64 logical processors), spread the workers over the groups in proportion to their size:
 * on Windows 10 every thread would otherwise start in the process's single group. Failures are ignored. */
static void worker_setup(HANDLE h, uint32_t id, set_thread_description_fn set_desc)
{
    WORD groups = GetActiveProcessorGroupCount();

    if (set_desc) {
        wchar_t name[32];
        swprintf(name, sizeof name / sizeof name[0], L"mgfe worker %u", id);
        set_desc(h, name);
    }
    if (groups > 1) {
        DWORD total = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
        DWORD slot = total ? id % total : 0;
        WORD g;
        for (g = 0; g < groups; ++g) {
            DWORD c = GetActiveProcessorCount(g);
            if (slot < c) {
                GROUP_AFFINITY ga;
                memset(&ga, 0, sizeof ga);
                ga.Group = g;
                ga.Mask = c >= 8 * sizeof(KAFFINITY) ? ~(KAFFINITY)0 : (((KAFFINITY)1 << c) - 1);
                SetThreadGroupAffinity(h, &ga, NULL);
                break;
            }
            slot -= c;
        }
    }
    /* compute workers yield to interactive threads: with every logical CPU busy at normal priority the app's main
     * thread and the GL driver thread starved (hover picks and glGet* waits of 15-165 ms per frame during CPU jobs).
     * Throughput is unchanged when nothing else wants the CPUs. */
    SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL);
}

/* ============================================================================================================ */
/* pool API                                                                                                     */
/* ============================================================================================================ */

gfx_pool *gfx_pool_create(uint32_t threads)
{
    gfx_pool *P;
    uint32_t i;
    HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
    set_thread_description_fn set_desc =
        k32 ? (set_thread_description_fn)GetProcAddress(k32, "SetThreadDescription") : NULL;

    if (threads == 0) {
        uint32_t c = gfx_cpu_count();
        threads = c > 1 ? c - 1 : 1;
    }
    if (threads > POOL_MAX_THREADS) threads = POOL_MAX_THREADS;

    P = (gfx_pool *)calloc(1, sizeof *P);
    if (!P) return NULL;
    P->threads = (HANDLE *)calloc(threads, sizeof *P->threads);
    P->args = (worker_arg *)calloc(threads, sizeof *P->args);
    if (!P->threads || !P->args) {
        free(P->threads);
        free(P->args);
        free(P);
        return NULL;
    }
    InitializeSRWLock(&P->lock);
    InitializeConditionVariable(&P->wake);
    InitializeSRWLock(&P->outside);
    P->outside_owner = 0;

    for (i = 0; i < threads; ++i) {
        uintptr_t h;
        P->args[i].pool = P;
        P->args[i].id = i;
        h = _beginthreadex(NULL, WORKER_STACK_RESERVE, worker_main, &P->args[i],
                           STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (h == 0) break;   /* out of resources: keep the workers started so far (ids stay contiguous) */
        P->threads[i] = (HANDLE)h;
        worker_setup((HANDLE)h, i, set_desc);
    }
    P->nthreads = i;
    if (i == 0) {
        free(P->threads);
        free(P->args);
        free(P);
        return NULL;
    }
    return P;
}

void gfx_pool_destroy(gfx_pool *P)
{
    uint32_t i;
    if (!P) return;
    /* Called from one of P's own workers it would have to join itself: refuse (the pool is leaked) rather
     * than deadlock. */
    if (tls_pool == P) return;

    AcquireSRWLockExclusive(&P->lock);
    P->shutdown = 1;
    ReleaseSRWLockExclusive(&P->lock);
    WakeAllConditionVariable(&P->wake);

    for (i = 0; i < P->nthreads; ++i) {   /* WaitForMultipleObjects is limited to 64 handles */
        WaitForSingleObject(P->threads[i], INFINITE);
        CloseHandle(P->threads[i]);
    }
    free(P->threads);
    free(P->args);
    free(P);
}

uint32_t gfx_pool_threads(const gfx_pool *P)
{
    return P ? P->nthreads : 0u;
}

void gfx_parallel_for(gfx_pool *P, uint32_t count, gfx_for_fn fn, void *arg)
{
    pf_job J;
    uint32_t want, i;
    LARGE_INTEGER freq;

    if (!fn || count == 0) return;
    if (!P) {                                   /* no pool: plain loop, worker 0 (= gfx_pool_threads(NULL)) */
        pf_sequential(count, fn, arg, 0);
        return;
    }
    if (tls_pool == P) {                        /* nested inside one of P's workers: inline, no deadlock */
        pf_sequential(count, fn, arg, tls_worker);
        return;
    }
    if ((DWORD)ld_acquire32(&P->outside_owner) == GetCurrentThreadId()) {
        /* nested call from fn on the thread that is P's outside caller right now: it already owns the caller id */
        pf_sequential(count, fn, arg, P->nthreads);
        return;
    }
    /* One outside caller at a time per pool: every outside caller uses the id nthreads, so two of them running at
     * once would share it (and any per-worker scratch indexed by it). Later callers wait here. */
    AcquireSRWLockExclusive(&P->outside);
    InterlockedExchange(&P->outside_owner, (LONG)GetCurrentThreadId());
    want = P->nthreads < count - 1 ? P->nthreads : count - 1;   /* the caller takes part as well */
    if (want == 0) {
        pf_sequential(count, fn, arg, P->nthreads);
        goto release;
    }

    memset(&J, 0, sizeof J);
    J.done = CreateEventW(NULL, FALSE, FALSE, NULL);
    if (!J.done) {                              /* out of kernel resources: still correct, just sequential */
        pf_sequential(count, fn, arg, P->nthreads);
        goto release;
    }
    QueryPerformanceFrequency(&freq);
    J.item.kind = ITEM_FOR;
    J.fn = fn;
    J.arg = arg;
    J.count = (LONG64)count;
    J.div = 2 * ((LONG64)want + 1);
    J.target = freq.QuadPart / PF_TARGET_DIV;
    if (J.target < 1) J.target = 1;
    J.next = 0;
    J.active = 1;                               /* the caller */
    J.want = want;
    J.taken = 0;

    AcquireSRWLockExclusive(&P->lock);
    queue_push(P, &J.item);
    ReleaseSRWLockExclusive(&P->lock);
    if (want >= P->nthreads) WakeAllConditionVariable(&P->wake);
    else for (i = 0; i < want; ++i) WakeConditionVariable(&P->wake);

    pf_work(&J, P->nthreads);                   /* the calling thread helps, with the last worker id */

    /* Every index is claimed. Helpers that have not started are removed and not waited for. */
    AcquireSRWLockExclusive(&P->lock);
    if (J.item.queued) queue_unlink(P, &J.item);
    ReleaseSRWLockExclusive(&P->lock);

    if (InterlockedDecrement(&J.active) != 0)   /* helpers still running claimed indices */
        WaitForSingleObject(J.done, INFINITE);  /* the last one to leave sets it */
    CloseHandle(J.done);
release:
    InterlockedExchange(&P->outside_owner, 0);
    ReleaseSRWLockExclusive(&P->outside);
}

/* ============================================================================================================ */
/* tasks                                                                                                        */
/* ============================================================================================================ */

gfx_task *gfx_task_submit(gfx_pool *P, gfx_task_fn fn, void *arg)
{
    gfx_task *t;
    if (!P || !fn) return NULL;
    t = (gfx_task *)calloc(1, sizeof *t);
    if (!t) return NULL;
    t->event = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!t->event) {
        free(t);
        return NULL;
    }
    t->item.kind = ITEM_TASK;
    t->pool = P;
    t->fn = fn;
    t->arg = arg;
    t->done = 0;
    t->refs = 2;

    AcquireSRWLockExclusive(&P->lock);
    if (P->shutdown) {                          /* the pool is being destroyed */
        ReleaseSRWLockExclusive(&P->lock);
        CloseHandle(t->event);
        free(t);
        return NULL;
    }
    queue_push(P, &t->item);
    ReleaseSRWLockExclusive(&P->lock);
    WakeConditionVariable(&P->wake);
    return t;
}

bool gfx_task_done(gfx_task *t)
{
    return t ? ld_acquire32(&t->done) != 0 : true;
}

void gfx_task_wait(gfx_task *t)
{
    gfx_pool *P;
    int run_here = 0;

    if (!t || ld_acquire32(&t->done)) return;
    P = t->pool;
    AcquireSRWLockExclusive(&P->lock);
    if (t->item.queued) {                       /* not started: run it here instead of waiting for a worker */
        queue_unlink(P, &t->item);
        run_here = 1;
    }
    ReleaseSRWLockExclusive(&P->lock);

    if (run_here) task_run(t);                  /* consumes the runner's reference; the handle's remains */
    else WaitForSingleObject(t->event, INFINITE);
}

void gfx_task_release(gfx_task *t)
{
    if (t) task_unref(t);                       /* safe even before completion: the runner holds its own ref */
}

/* ============================================================================================================ */
/* mutex                                                                                                        */
/* ============================================================================================================ */

_Static_assert(sizeof(SRWLOCK) == sizeof(((gfx_mutex *)0)->opaque), "gfx_mutex must be exactly SRWLOCK-sized");
_Static_assert(_Alignof(SRWLOCK) <= _Alignof(gfx_mutex), "gfx_mutex must be aligned like an SRWLOCK");

/* An SRWLOCK is one pointer-sized word that is 0 when unlocked, so a zero-initialised gfx_mutex is a valid
 * unlocked mutex and no destroy function is needed. Not recursive. */
static PSRWLOCK mutex_srw(gfx_mutex *m)
{
    return (PSRWLOCK)(void *)&m->opaque;
}

void gfx_mutex_init(gfx_mutex *m)
{
    InitializeSRWLock(mutex_srw(m));
}

void gfx_mutex_lock(gfx_mutex *m)
{
    AcquireSRWLockExclusive(mutex_srw(m));
}

void gfx_mutex_unlock(gfx_mutex *m)
{
    ReleaseSRWLockExclusive(mutex_srw(m));
}

/* ============================================================================================================ */
/* atomics: read-modify-write and stores are Interlocked (full barrier, sequentially consistent); loads are     */
/* acquire loads                                                                                                */
/* ============================================================================================================ */

uint32_t gfx_atomic_inc_u32(volatile uint32_t *v)
{
    return (uint32_t)InterlockedIncrement((volatile LONG *)v);
}

uint32_t gfx_atomic_add_u32(volatile uint32_t *v, uint32_t x)
{
    /* InterlockedExchangeAdd returns the old value; unsigned arithmetic wraps mod 2^32 */
    return (uint32_t)InterlockedExchangeAdd((volatile LONG *)v, (LONG)x) + x;
}

uint32_t gfx_atomic_load_u32(const volatile uint32_t *v)
{
    return (uint32_t)ld_acquire32((const volatile LONG *)v);
}

void gfx_atomic_store_u32(volatile uint32_t *v, uint32_t x)
{
    InterlockedExchange((volatile LONG *)v, (LONG)x);
}

int gfx_atomic_load_int(const volatile int *v)
{
    return (int)ld_acquire32((const volatile LONG *)v);
}

void gfx_atomic_store_int(volatile int *v, int x)
{
    InterlockedExchange((volatile LONG *)v, (LONG)x);
}

/* ============================================================================================================ */
/* executable directory                                                                                         */
/* ============================================================================================================ */

#define EXE_PATH_WCAP 32768u                    /* longest Windows path (UTF-16 units) */
#define EXE_DIR_CAP   (3u * EXE_PATH_WCAP)      /* worst case of a UTF-8 active code page */

static INIT_ONCE g_exe_once = INIT_ONCE_STATIC_INIT;
static char g_exe_dir[EXE_DIR_CAP];             /* written once inside InitOnceExecuteOnce, then read-only */

/* UTF-16 -> active ANSI code page (what fopen and the *A APIs expect). Fails if a character is not
 * representable (it would turn into '?', which cannot appear in a valid path). */
static int wide_to_acp(const wchar_t *w, char *out, int cap)
{
    BOOL lossy = FALSE;
    int n;
    if (GetACP() == CP_UTF8)   /* UTF-8 process code page: lossless; the lossy flag must be NULL here */
        n = WideCharToMultiByte(CP_UTF8, 0, w, -1, out, cap, NULL, NULL);
    else
        n = WideCharToMultiByte(CP_ACP, WC_NO_BEST_FIT_CHARS, w, -1, out, cap, NULL, &lossy);
    return n > 0 && !lossy;
}

/* The directory is cut on the UTF-16 path (a backslash byte can be the trail byte of a DBCS character, so the
 * ANSI string from GetModuleFileNameA cannot be cut safely) and then converted to the ANSI code page. If the
 * directory is not representable there (e.g. a Cyrillic user name on a Western code page), the 8.3 short form
 * is used, which is plain ASCII when short names are enabled on the volume. Last resort: ".\". */
static void exe_dir_compute(char *out, size_t cap)
{
    wchar_t *wpath = (wchar_t *)malloc(EXE_PATH_WCAP * sizeof(wchar_t));
    wchar_t *wshort = (wchar_t *)malloc(EXE_PATH_WCAP * sizeof(wchar_t));
    int ok = 0;

    if (wpath && wshort) {
        DWORD n = GetModuleFileNameW(NULL, wpath, EXE_PATH_WCAP);
        if (n > 0 && n < EXE_PATH_WCAP) {
            wchar_t *sep = NULL, *s;
            for (s = wpath; *s; ++s)
                if (*s == L'\\' || *s == L'/') sep = s;
            if (sep) {
                sep[1] = L'\0';                 /* keep the trailing separator */
                ok = wide_to_acp(wpath, out, (int)cap);
                if (!ok) {
                    DWORD m = GetShortPathNameW(wpath, wshort, EXE_PATH_WCAP);
                    ok = m > 0 && m < EXE_PATH_WCAP && wide_to_acp(wshort, out, (int)cap);
                }
            }
        }
    }
    free(wpath);
    free(wshort);

    if (ok) {
        size_t len = strlen(out);
        if (len == 0) ok = 0;
        else if (out[len - 1] != '\\' && out[len - 1] != '/') {
            if (len + 1 < cap) {
                out[len] = '\\';
                out[len + 1] = '\0';
            } else {
                ok = 0;
            }
        }
    }
    if (!ok) {
        out[0] = '.';
        out[1] = '\\';
        out[2] = '\0';
    }
}

static BOOL CALLBACK exe_dir_once(PINIT_ONCE once, PVOID param, PVOID *context)
{
    (void)once;
    (void)param;
    (void)context;
    exe_dir_compute(g_exe_dir, sizeof g_exe_dir);
    return TRUE;
}

const char *gfx_exe_dir(void)
{
    InitOnceExecuteOnce(&g_exe_once, exe_dir_once, NULL, NULL);
    return g_exe_dir;
}
