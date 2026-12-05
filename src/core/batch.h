/* batch.h - many chains at once (all solar systems of a galaxy): CPU reference and GPU dispatch. SPEC 8. */
#ifndef BATCH_H
#define BATCH_H

#include "chain.h"
#include "gpu_abi.h"

typedef enum { BATCH_CPU = 0, BATCH_GPU = 1, BATCH_AUTO = 2 } batch_device;

/* hash of a row (n elements) exactly as defined in gpu_abi.h, over base-p digits element-major */
uint64_t batch_hash_row(const gf_field *F, uint32_t n, const gf_limb *row);

/* One chain without storing planets; same semantics as chain_run (no symmetry detection). */
int batch_chain_summary(const gf_field *F, uint32_t n, const gf_limb *start_row, chain_rule rule,
                        uint32_t max_planets, mgfe_batch_result *out, volatile const int *cancel);

/* d->count chains on the CPU using `threads` workers (0 = all cores). Each chain builds its own gf_field
 * from d->irrs. progress counts finished chains. Returns GFX_OK, an error, or GFX_ERR_CANCELLED. */
int batch_run_cpu(const mgfe_batch_desc *d, mgfe_batch_result *out, uint32_t threads,
                  volatile const int *cancel, volatile uint32_t *progress);

/* Same on the GPU through mgfe_cuda.dll (see gpu.h). GFX_ERR_UNSUPPORTED if no backend is loaded. */
int batch_run_gpu(const mgfe_batch_desc *d, mgfe_batch_result *out, volatile const int *cancel,
                  volatile uint32_t *progress);

/* Dispatch: BATCH_AUTO uses the GPU when loaded and the batch has more chains than the measured break-even of its
 * field family (the GPU runs one chain per thread and is slower than the CPU for small batches), else the CPU. */
int batch_run(const mgfe_batch_desc *d, mgfe_batch_result *out, batch_device dev, volatile const int *cancel,
              volatile uint32_t *progress, batch_device *used);
/* The device BATCH_AUTO would choose for d (before any fallback): for estimates (SPEC 8.4). */
batch_device batch_auto_device(const mgfe_batch_desc *d);

/* Measured throughput in rounds per second for GF(p^k), n x n, on a device (short benchmark, at most `seconds`
 * long unless a single round takes longer). Used for time estimates (SPEC 8.4). The GPU is measured at the chain
 * count of a default galaxy (all IRRs up to 4096, else 256 sampled), as its rate depends on the count. Returns 0 if
 * the device is unavailable or does not support the field. */
double batch_benchmark(uint32_t p, uint32_t k, uint32_t n, batch_device dev, double seconds);
/* (leftovers) what batch_benchmark_ex measured besides the rate */
typedef struct {
    double   fixed_seconds;   /* GPU: the fixed cost of one batch call (allocation, the Rabin test of every modulus,
                                 launches), which a batch pays once and the rate excludes; 0 on the CPU */
    bool     bound;           /* GPU: the time per round could not be told apart from that fixed cost within the time
                                 allowed, so the rate is a lower bound (a time estimated from it is an upper bound) */
    uint32_t runs;            /* batches the benchmark ran */
    double   seconds;         /* how long the benchmark took */
} batch_bench_info;

/* (leftovers) The same for a batch of `chains` chains (0: the default galaxy count above; the GPU's rate grows with
 * the count, the CPU's does not). The GPU's rate is the per-round throughput, info->fixed_seconds the fixed cost of
 * one call. The GPU's benchmark may run past `seconds` - up to 8 times its first call, at most 2 s - when that call is
 * so slow that the runs a fit needs do not fit otherwise (k = 64 fields, tens of thousands of chains). job_work: the
 * rounds of the batch the estimate is for (0: unknown); once its fit is good, the GPU's benchmark starts no run that
 * would make it last longer than that batch is predicted to. info may be NULL. */
double batch_benchmark_ex(uint32_t p, uint32_t k, uint32_t n, batch_device dev, double seconds, uint32_t chains,
                          double job_work, batch_bench_info *info);

#endif
