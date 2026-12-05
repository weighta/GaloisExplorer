/* gpu_abi.h - flat C ABI shared by the host (C) and the CUDA backend mgfe_cuda.dll.
 * Plain C, no other includes besides <stdint.h>, so nvcc and cl both compile it. SPEC 8.5. */
#ifndef GPU_ABI_H
#define GPU_ABI_H

#include <stdint.h>

#define MGFE_GPU_ABI_VERSION 1

/* One batch = many chains in the same field size GF(p^k), one IRR per chain, all starting from the same
 * base-p digits (the start row's digits do not depend on the IRR, SPEC 2.3). */
typedef struct {
    uint32_t abi_version;          /* MGFE_GPU_ABI_VERSION */
    uint32_t p, k, n;              /* field GF(p^k), matrix n x n (n <= 16) */
    uint32_t rule;                 /* chain_rule (0..3) */
    uint32_t max_planets;          /* planet limit (CH_CAPPED) */
    uint32_t count;                /* number of chains */
    const uint32_t *irrs;          /* count * (k+1) coefficients, constant first, monic */
    const uint32_t *start_digits;  /* n * k base-p digits: element i digit t at [i*k + t] */
} mgfe_batch_desc;

/* Result semantics are identical to chain_run (chain.h):
 *   status: chain_status value; rounds / loop_len / zero_events as in chain_t;
 *   final_hash: batch_hash_row() of the last stored planet
 *     (BLOCKED: the dead planet; LOOP: P_{L-1}; CAPPED: P_{max_planets-1}; BLOCKED_ZERO: P_{rounds}). */
typedef struct {
    uint32_t status;
    uint32_t rounds;
    uint32_t loop_len;
    uint32_t zero_events;
    uint64_t final_hash;
} mgfe_batch_result;

typedef struct {
    int      available;            /* 1 if a CUDA device is usable */
    char     name[128];
    uint64_t mem_bytes;
    int      cc_major, cc_minor;
    int      sm_count;
    int      abi_version;
    char     error[256];
} mgfe_gpu_info;

/* Exported by mgfe_cuda.dll (extern "C", __declspec(dllexport)):
 *   int mgfe_gpu_info_get(mgfe_gpu_info *out);
 *   int mgfe_gpu_batch(const mgfe_batch_desc *d, mgfe_batch_result *out,
 *                      volatile const int *cancel, volatile uint32_t *progress);
 * Return 0 on success or a negative gfx_err code. progress counts finished chains. */
typedef int (*mgfe_gpu_info_fn)(mgfe_gpu_info *out);
typedef int (*mgfe_gpu_batch_fn)(const mgfe_batch_desc *d, mgfe_batch_result *out,
                                 volatile const int *cancel, volatile uint32_t *progress);

/* Hash of a row given as base-p digits (n*k digits, element-major). Must be identical on host and device:
 *   h = 0xCBF29CE484222325; for each digit x in order: h = (h ^ (x + 0x9E3779B97F4A7C15 + (h << 6) + (h >> 2))) * 0x100000001B3
 * (all arithmetic mod 2^64). */
#define MGFE_HASH_INIT 0xCBF29CE484222325ull

#endif
