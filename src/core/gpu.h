/* gpu.h - runtime loader for the optional CUDA backend (mgfe_cuda.dll). Implementation: gpu_loader.c.
 * The application must work without it (CPU fallback, SPEC 8.5). */
#ifndef GPU_H
#define GPU_H

#include "gfx_common.h"
#include "gpu_abi.h"

/* dll_path NULL -> "<exe dir>/mgfe_cuda.dll". Fills info (available = 0 with an error message on failure).
 * Returns GFX_OK when a usable device was found, GFX_ERR_UNSUPPORTED otherwise. Safe to call repeatedly. */
int  gpu_load(const char *dll_path, mgfe_gpu_info *info);
bool gpu_is_loaded(void);
const mgfe_gpu_info *gpu_info(void);
int  gpu_batch(const mgfe_batch_desc *d, mgfe_batch_result *out, volatile const int *cancel, volatile uint32_t *progress);
void gpu_unload(void);

#endif
