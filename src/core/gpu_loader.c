/* gpu_loader.c - run-time loader for the optional CUDA backend mgfe_cuda.dll (gpu.h, ABI in gpu_abi.h).
 * Part of the Multi-Galois Field Explorer (MGFE). See docs/SPEC.md 8.5: the application must work without the
 * backend (CPU fallback with identical results), so nothing here may crash when the DLL, one of its
 * dependencies or the NVIDIA driver is missing. Every failure is reported in mgfe_gpu_info.error and as
 * GFX_ERR_UNSUPPORTED, and the caller computes on the CPU.
 *
 * State and thread safety (one backend per process, so the state is static; gpu.h has no handle type):
 *   - One SRWLOCK guards the module handle, the entry points, the in-flight count and the path.
 *   - gpu_load / gpu_unload hold it exclusively for their whole duration; LoadLibrary and the device query run
 *     under it (CUDA driver initialisation can take a second).
 *   - gpu_batch holds it only to check the state and register itself as in flight, then calls the backend
 *     WITHOUT the lock: several batches may run at once, and nothing else waits behind a long batch.
 *     Unloading clears the loaded flag first (new batches are refused) and then waits on a condition variable
 *     until no batch is in flight before FreeLibrary, so code is never unmapped under a running batch.
 *   - gpu_is_loaded() and gpu_info() never take the lock: an atomic flag, and an atomically published pointer
 *     to one of two info snapshots (a reader sees a consistent snapshot unless two further gpu_load/gpu_unload
 *     calls complete while it is still reading).
 *   - Calls into the DLL are wrapped in structured exception handling. A backend that raises an exception
 *     (access violation, ...) is disabled for good: it is never called again and never unloaded (its DllMain
 *     could fault as well), and the application keeps running on the CPU. "For good" holds for the whole process:
 *     the module handle is remembered (g_broken_mods), and a later gpu_load that gets the same still-mapped module
 *     back from LoadLibrary drops that extra reference again and refuses it.
 *   - Batch semantics match batch_run_cpu (batch.c): the descriptor checks are the same (GFX_ERR_ARG, NOT_PRIME,
 *     RANGE for a start digit >= p, all before anything runs, *progress reset to 0 first), and once a batch has
 *     run, *progress ends at count whether it finished, was cancelled or stopped at a bad IRR (the CPU counts
 *     every finished, cancelled and failed chain).
 */
#include "gpu.h"
#include "threads.h"

#include <windows.h>
#include <intrin.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define GPU_DLL_NAME    "mgfe_cuda.dll"
#define GPU_SYM_INFO    "mgfe_gpu_info_get"   /* entry point names from gpu_abi.h */
#define GPU_SYM_BATCH   "mgfe_gpu_batch"
#define GPU_PATH_CAP    4096
#define GPU_MAX_RULE    3u                    /* chain_rule values are 0..3 (gpu_abi.h, chain.h) */
#define GPU_MAX_BROKEN  8u                    /* crashed modules remembered (each is leaked, so few can exist) */

static SRWLOCK            g_lock = SRWLOCK_INIT;
static CONDITION_VARIABLE g_idle = CONDITION_VARIABLE_INIT;  /* signalled when g_inflight drops to 0 */
static HMODULE            g_dll;           /* lock: the loaded module (NULL if none) */
static mgfe_gpu_batch_fn  g_batch;         /* lock */
static uint32_t           g_inflight;      /* lock: gpu_batch calls currently inside the backend */
static int                g_broken;        /* lock: the backend raised an exception: never call or free it */
static HMODULE            g_broken_mods[GPU_MAX_BROKEN];  /* lock: every module that ever crashed (still mapped) */
static uint32_t           g_nbroken;       /* lock */
static volatile LONG      g_loaded;        /* 1 while batches may start; written under the lock, read lock-free */
static char               g_path[GPU_PATH_CAP];  /* lock: full path of the loaded module */

#define GPU_INFO_INIT { 0, "", 0, 0, 0, 0, 0, "GPU backend not loaded" }
static mgfe_gpu_info          g_info_buf[2] = { GPU_INFO_INIT, GPU_INFO_INIT };
static mgfe_gpu_info *volatile g_info_cur = &g_info_buf[0];   /* published snapshot */

/* ---------- small helpers ---------- */

static __forceinline LONG ld_acquire32(const volatile LONG *p)
{
#if defined(_M_X64) || defined(_M_IX86)
    LONG v = *p;
    _ReadWriteBarrier();
    return v;
#else
    return ReadAcquire(p);
#endif
}

static __forceinline mgfe_gpu_info *info_current(void)
{
#if defined(_M_X64) || defined(_M_IX86)
    mgfe_gpu_info *p = g_info_cur;
    _ReadWriteBarrier();
    return p;
#else
    return (mgfe_gpu_info *)ReadPointerAcquire((PVOID const volatile *)&g_info_cur);
#endif
}

/* copy into the snapshot that is not published, then publish it (lock held) */
static void info_publish_locked(const mgfe_gpu_info *src)
{
    mgfe_gpu_info *dst = (info_current() == &g_info_buf[0]) ? &g_info_buf[1] : &g_info_buf[0];
    *dst = *src;
    InterlockedExchangePointer((PVOID volatile *)&g_info_cur, dst);
}

static void set_error(mgfe_gpu_info *r, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(r->error, sizeof r->error, fmt, ap);   /* C99 semantics in the UCRT: always terminated */
    va_end(ap);
    r->available = 0;
}

static void win32_error_text(DWORD err, char *buf, size_t cap)
{
    DWORD n = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, err,
                             MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), buf, (DWORD)cap, NULL);
    if (n == 0 || n >= cap) {
        snprintf(buf, cap, "Win32 error %lu", (unsigned long)err);
        return;
    }
    while (n > 0 && (buf[n - 1] == '\r' || buf[n - 1] == '\n' || buf[n - 1] == ' ' || buf[n - 1] == '.'))
        buf[--n] = '\0';
}

/* ---------- guarded calls into the DLL ---------- */

static int seh_filter(DWORD code, DWORD *out)
{
    if (code == EXCEPTION_STACK_OVERFLOW) return EXCEPTION_CONTINUE_SEARCH;   /* not safely recoverable */
    *out = code ? code : 1u;
    return EXCEPTION_EXECUTE_HANDLER;
}

static int guarded_info(mgfe_gpu_info_fn fn, mgfe_gpu_info *out, DWORD *exc)
{
    int rc = GFX_ERR_UNSUPPORTED;
    *exc = 0;
    __try {
        rc = fn(out);
    } __except (seh_filter(GetExceptionCode(), exc)) {
        rc = GFX_ERR_UNSUPPORTED;
    }
    return rc;
}

static int guarded_batch(mgfe_gpu_batch_fn fn, const mgfe_batch_desc *d, mgfe_batch_result *out,
                         volatile const int *cancel, volatile uint32_t *progress, DWORD *exc)
{
    int rc = GFX_ERR_UNSUPPORTED;
    *exc = 0;
    __try {
        rc = fn(d, out, cancel, progress);
    } __except (seh_filter(GetExceptionCode(), exc)) {
        rc = GFX_ERR_UNSUPPORTED;
    }
    return rc;
}

/* ---------- crashed modules (lock held) ---------- */

static bool module_is_broken(HMODULE h)
{
    uint32_t i;
    for (i = 0; i < g_nbroken; i++)
        if (g_broken_mods[i] == h) return true;
    return false;
}

/* Remember a module that raised an exception. It stays mapped (it is never freed), so its handle stays unique for
 * the life of the process. If the list is full the module is still never called again in its current load (g_broken);
 * eight different crashed backends in one process do not happen in practice. */
static void module_mark_broken(HMODULE h)
{
    if (!h || module_is_broken(h)) return;
    if (g_nbroken < GPU_MAX_BROKEN) g_broken_mods[g_nbroken++] = h;
}

/* ---------- load / unload (lock held) ---------- */

/* dll_path NULL or "" -> <exe dir>mgfe_cuda.dll. Always made absolute: LOAD_WITH_ALTERED_SEARCH_PATH is
 * undefined for relative paths. */
static int resolve_path(const char *dll_path, char *out, size_t cap, mgfe_gpu_info *r)
{
    char tmp[GPU_PATH_CAP];
    const char *src = dll_path;
    DWORD n;

    if (!src || !src[0]) {
        int m = snprintf(tmp, sizeof tmp, "%s%s", gfx_exe_dir(), GPU_DLL_NAME);
        if (m < 0 || (size_t)m >= sizeof tmp) {
            set_error(r, "GPU backend path too long");
            return 0;
        }
        src = tmp;
    }
    n = GetFullPathNameA(src, (DWORD)cap, out, NULL);
    if (n == 0) {
        set_error(r, "invalid GPU backend path: %s", src);
        return 0;
    }
    if (n >= cap) {
        set_error(r, "GPU backend path too long: %s", src);
        return 0;
    }
    return 1;
}

static void describe_load_error(DWORD err, const char *path, mgfe_gpu_info *r)
{
    char sys[160];
    switch (err) {
    case ERROR_MOD_NOT_FOUND:      /* 126; the file itself exists (checked before), so a dependency is missing */
        set_error(r, "cannot load the GPU backend: a DLL it needs is missing (CUDA runtime or NVIDIA driver?): %s",
                  path);
        break;
    case ERROR_PROC_NOT_FOUND:     /* 127 */
        set_error(r, "cannot load the GPU backend: a DLL it needs lacks a function (NVIDIA driver too old?): %s",
                  path);
        break;
    case ERROR_BAD_EXE_FORMAT:     /* 193 */
        set_error(r, "cannot load the GPU backend: not a valid %s Windows DLL: %s",
                  sizeof(void *) == 8 ? "64-bit" : "32-bit", path);
        break;
    case ERROR_DLL_INIT_FAILED:    /* 1114 */
        set_error(r, "cannot load the GPU backend: its initialisation failed: %s", path);
        break;
    default:
        win32_error_text(err, sys, sizeof sys);
        set_error(r, "cannot load the GPU backend (error %lu: %s): %s", (unsigned long)err, sys, path);
        break;
    }
}

/* Refuse new batches, wait until none is in flight, release the module. */
static void unload_locked(void)
{
    for (;;) {
        InterlockedExchange(&g_loaded, 0);
        if (g_inflight == 0) break;
        /* Releases the lock while waiting. Another gpu_load may run meanwhile; the loop re-clears the flag,
         * and from the final check to FreeLibrary the lock is held, so no batch can enter. */
        SleepConditionVariableSRW(&g_idle, &g_lock, INFINITE, 0);
    }
    if (g_dll) {
        if (!g_broken) FreeLibrary(g_dll);   /* a broken module is leaked on purpose */
        g_dll = NULL;
        g_batch = NULL;
    }
    g_broken = 0;
    g_path[0] = '\0';
}

static int load_locked(const char *path, mgfe_gpu_info *r)
{
    DWORD attr, err, old_mode = 0, exc = 0;
    HMODULE h;
    mgfe_gpu_info_fn info_fn;
    mgfe_gpu_batch_fn batch_fn;
    mgfe_gpu_info tmp;
    int rc;

    attr = GetFileAttributesA(path);
    if (attr == INVALID_FILE_ATTRIBUTES) {
        set_error(r, "GPU backend not found: %s", path);
        return GFX_ERR_UNSUPPORTED;
    }
    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        set_error(r, "GPU backend path is a directory: %s", path);
        return GFX_ERR_UNSUPPORTED;
    }

    /* no system message boxes for this thread while loading; dependencies are searched next to the DLL first */
    SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX, &old_mode);
    h = LoadLibraryExA(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    err = h ? 0 : GetLastError();
    SetThreadErrorMode(old_mode, NULL);
    if (!h) {
        describe_load_error(err, path, r);
        return GFX_ERR_UNSUPPORTED;
    }
    if (module_is_broken(h)) {
        /* the same module crashed earlier and was leaked mapped: LoadLibrary handed it back with one more reference,
         * which is dropped again (the leaked reference keeps it mapped, so no DllMain runs) */
        FreeLibrary(h);
        set_error(r, "the GPU backend crashed earlier in this process and stays disabled until the application "
                     "restarts: %s", path);
        return GFX_ERR_UNSUPPORTED;
    }

    info_fn = (mgfe_gpu_info_fn)GetProcAddress(h, GPU_SYM_INFO);
    batch_fn = (mgfe_gpu_batch_fn)GetProcAddress(h, GPU_SYM_BATCH);
    if (!info_fn || !batch_fn) {
        set_error(r, "not an MGFE GPU backend (export %s missing): %s", info_fn ? GPU_SYM_BATCH : GPU_SYM_INFO,
                  path);
        FreeLibrary(h);
        return GFX_ERR_UNSUPPORTED;
    }

    memset(&tmp, 0, sizeof tmp);
    rc = guarded_info(info_fn, &tmp, &exc);
    if (exc) {
        module_mark_broken(h);
        memset(r, 0, sizeof *r);
        set_error(r, "GPU backend crashed while querying the device (exception 0x%08lX); it stays disabled",
                  (unsigned long)exc);
        return GFX_ERR_UNSUPPORTED;          /* no FreeLibrary: the module's state is unknown */
    }
    tmp.name[sizeof tmp.name - 1] = '\0';    /* never trust the DLL to terminate its strings */
    tmp.error[sizeof tmp.error - 1] = '\0';

    if (rc == 0 && tmp.available && tmp.abi_version == MGFE_GPU_ABI_VERSION) {
        g_dll = h;
        g_batch = batch_fn;
        g_broken = 0;
        memcpy(g_path, path, strlen(path) + 1);   /* path < GPU_PATH_CAP (resolve_path) */
        *r = tmp;
        r->available = 1;
        r->error[0] = '\0';
        InterlockedExchange(&g_loaded, 1);
        return GFX_OK;
    }

    if (tmp.abi_version != 0 && tmp.abi_version != MGFE_GPU_ABI_VERSION) {
        /* checked first: with a different ABI not even the layout of the info struct can be trusted */
        memset(r, 0, sizeof *r);
        r->abi_version = tmp.abi_version;
        set_error(r, "GPU backend ABI version %d does not match the application (%d); rebuild mgfe_cuda.dll: %s",
                  tmp.abi_version, MGFE_GPU_ABI_VERSION, path);
    } else if (rc != 0 || !tmp.available) {
        *r = tmp;                                 /* keep what the backend found out about the device */
        r->available = 0;
        if (!r->error[0])
            set_error(r, "no usable CUDA device (%s returned %d)", GPU_SYM_INFO, rc);
    } else {
        memset(r, 0, sizeof *r);
        set_error(r, "GPU backend did not report its ABI version (expected %d): %s", MGFE_GPU_ABI_VERSION, path);
    }
    FreeLibrary(h);
    return GFX_ERR_UNSUPPORTED;
}

/* ---------- public API ---------- */

int gpu_load(const char *dll_path, mgfe_gpu_info *info)
{
    mgfe_gpu_info r;
    char path[GPU_PATH_CAP];
    int rc, path_ok;

    memset(&r, 0, sizeof r);
    path_ok = resolve_path(dll_path, path, sizeof path, &r);

    AcquireSRWLockExclusive(&g_lock);
    if (path_ok && g_dll && !g_broken && g_loaded && _stricmp(path, g_path) == 0) {
        r = *info_current();                      /* already loaded from this path */
        rc = GFX_OK;
    } else {
        /* the state after gpu_load always reflects this request: drop the current backend first */
        unload_locked();
        rc = path_ok ? load_locked(path, &r) : GFX_ERR_UNSUPPORTED;
        info_publish_locked(&r);
    }
    ReleaseSRWLockExclusive(&g_lock);

    if (info) *info = r;
    return rc;
}

bool gpu_is_loaded(void)
{
    return ld_acquire32(&g_loaded) != 0;
}

const mgfe_gpu_info *gpu_info(void)
{
    return info_current();
}

/* The descriptor checks of batch_run_cpu (batch.c check_desc), in the same order and with the same codes, so both
 * devices reject a bad descriptor alike before any chain runs; they also protect the backend from reading out of
 * bounds. Range limits the backend may have beyond these (field size, planet limit) are its own business. */
static int validate_desc(const mgfe_batch_desc *d, const mgfe_batch_result *out)
{
    size_t i, nd;
    if (!d) return GFX_ERR_ARG;
    if (d->abi_version != MGFE_GPU_ABI_VERSION) return GFX_ERR_ARG;   /* uninitialised or foreign descriptor */
    if (d->count == 0) return GFX_OK;
    if (!out || !d->irrs || !d->start_digits) return GFX_ERR_ARG;
    if (d->p < 2 || d->k < 1 || d->k > GF_MAX_K || d->n < 1 || d->n > MAT_MAX_N || d->rule > GPU_MAX_RULE ||
        d->max_planets < 1)
        return GFX_ERR_ARG;
    if (!gfx_is_prime_u64(d->p)) return GFX_ERR_NOT_PRIME;
    nd = (size_t)d->n * d->k;
    for (i = 0; i < nd; i++)
        if (d->start_digits[i] >= d->p) return GFX_ERR_RANGE;
    return GFX_OK;
}

int gpu_batch(const mgfe_batch_desc *d, mgfe_batch_result *out, volatile const int *cancel,
              volatile uint32_t *progress)
{
    mgfe_gpu_batch_fn fn;
    DWORD exc = 0;
    int rc;

    if (progress) *progress = 0;                                 /* as batch_run_cpu: before any check */
    if (!ld_acquire32(&g_loaded)) return GFX_ERR_UNSUPPORTED;   /* no backend: before any argument check */
    rc = validate_desc(d, out);
    if (rc != GFX_OK) return rc;
    if (d->count == 0) return GFX_OK;

    AcquireSRWLockExclusive(&g_lock);
    if (!g_loaded || !g_batch) {                 /* unloaded meanwhile */
        ReleaseSRWLockExclusive(&g_lock);
        return GFX_ERR_UNSUPPORTED;
    }
    fn = g_batch;
    ++g_inflight;                                /* keeps the module mapped until we are back */
    ReleaseSRWLockExclusive(&g_lock);

    rc = guarded_batch(fn, d, out, cancel, progress, &exc);
    /* every chain is finished, cancelled or stopped at a bad IRR: the CPU's progress ends at count then (it counts
     * failed and cancelled chains too); the backend only counts the chains it completed */
    if (!exc && progress && (rc == GFX_OK || rc == GFX_ERR_CANCELLED || rc == GFX_ERR_REDUCIBLE || rc == GFX_ERR_RANGE))
        *progress = d->count;

    AcquireSRWLockExclusive(&g_lock);
    if (exc) {
        mgfe_gpu_info r = *info_current();
        g_broken = 1;
        module_mark_broken(g_dll);   /* g_dll is still this module: unloading waits for g_inflight to reach 0 */
        InterlockedExchange(&g_loaded, 0);
        r.available = 0;
        snprintf(r.error, sizeof r.error,
                 "GPU backend crashed during a batch (exception 0x%08lX) and was disabled; computing on the CPU",
                 (unsigned long)exc);
        info_publish_locked(&r);
        rc = GFX_ERR_UNSUPPORTED;
    }
    if (--g_inflight == 0) WakeAllConditionVariable(&g_idle);
    ReleaseSRWLockExclusive(&g_lock);
    return rc;
}

void gpu_unload(void)
{
    AcquireSRWLockExclusive(&g_lock);
    if (g_dll) {
        mgfe_gpu_info r;
        unload_locked();
        memset(&r, 0, sizeof r);
        snprintf(r.error, sizeof r.error, "GPU backend unloaded");
        info_publish_locked(&r);
    }
    ReleaseSRWLockExclusive(&g_lock);
}
