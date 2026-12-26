/* vram.h — graphics memory, handed out by a list in main memory. */
#ifndef GX_VRAM_H
#define GX_VRAM_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void *vram_memalign(uint32_t align, uint32_t bytes);
void  vram_free(void *ptr);
/* KB in use, KB free, the largest free piece in KB, pieces in use */
void  vram_state(uint32_t out[4]);
#ifdef __cplusplus
}
#endif
#ifndef VRAM_ITSELF
#define rsxMemalign(align, bytes) vram_memalign((uint32_t)(align), (uint32_t)(bytes))
#define rsxFree(ptr)              vram_free(ptr)
#endif
#endif
