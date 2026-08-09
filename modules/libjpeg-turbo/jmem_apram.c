/*
 * jmem_apram.c — libjpeg-turbo memory backend backed by a dedicated APRAM
 * bump allocator.
 *
 * Replaces upstream src/jmemnobs.c (which routes to the system malloc/free)
 * for the AP-core software JPEG decode path. libjpeg's typical per-decompress
 * working set is ~30-50KB (huffman/quant tables, MCU workspace, upsampling
 * buffers); when this lives in the SDK's PSRAM heap it suffers a cache miss
 * on first touch of every cache line (PSRAM is cached on AP), wasting tens of
 * milliseconds per frame in PSRAM read latency.
 *
 * APRAM is on-chip SRAM, uncached, single-cycle CPU access. Routing libjpeg's
 * allocations here removes that latency entirely.
 *
 * Allocation strategy: bump (linear) allocator backed by a static APRAM
 * buffer. libjpeg's memory manager pools all allocations and frees them all
 * together at jpeg_destroy_decompress, so we never need to reuse memory
 * within a single decode — bump-and-reset is sufficient. The bump pointer
 * resets in jpeg_mem_init() which libjpeg calls once per jpeg_create_decompress.
 *
 * Trade-offs: free_small/free_large are no-ops, so memory is only reclaimed
 * at decompress create time. As long as exactly one decode is in flight per
 * AP boot at a time (true for our IPC handler), this is safe.
 *
 * Sizing: 64KB covers 640×360 q5 MJPEG comfortably (measured ~30-50KB per
 * decode). Increase APRAM_LIBJPEG_HEAP_SIZE if larger frames are decoded.
 */

#define JPEG_INTERNALS
#include "jinclude.h"
#include "jpeglib.h"
#include "jmemsys.h"

#include <stddef.h>
#include <stdint.h>

/* Buffer is owned and allocated by the CP side (in CP's .apram.libjpeg_heap
 * section); CP and AP cannot both place static data in APRAM at conflicting
 * addresses since they're linked separately but share the physical APRAM
 * memory at 0x20050000. AP receives the buffer address+size via the IPC
 * request, then calls `jmem_apram_set_buffer()` before jpeg_create_decompress
 * so this allocator routes libjpeg's small/large allocations there. */
static uint8_t *s_jpeg_heap;
static size_t   s_jpeg_heap_size;
static size_t   s_jpeg_offset;  /* bump pointer, bytes from s_jpeg_heap base */

/* Set by AP-side handler before each decode. Public symbol consumed by the
 * AP firmware's IPC handler at samples/media/avi_player/remote/src/main.c. */
void jmem_apram_set_buffer(void *buf, size_t size)
{
  s_jpeg_heap      = (uint8_t *)buf;
  s_jpeg_heap_size = size;
  /* offset is reset by jpeg_mem_init() (called inside jpeg_create_decompress) */
}

/* Round-up to 8-byte boundary so all returned pointers satisfy the strictest
 * alignment libjpeg might assume for its internal structs. */
static inline size_t align_up_8(size_t x)
{
  return (x + 7U) & ~(size_t)7U;
}

GLOBAL(void *)
jpeg_get_small(j_common_ptr cinfo, size_t sizeofobject)
{
  if (s_jpeg_heap == NULL) return NULL;  /* setter not called */
  size_t aligned = align_up_8(s_jpeg_offset);
  if (aligned + sizeofobject > s_jpeg_heap_size) {
    return NULL;  /* libjpeg's caller treats NULL as out-of-memory → ERREXIT */
  }
  void *p = &s_jpeg_heap[aligned];
  s_jpeg_offset = aligned + sizeofobject;
  return p;
}

GLOBAL(void)
jpeg_free_small(j_common_ptr cinfo, void *object, size_t sizeofobject)
{
  /* Bump allocator: per-object frees are no-ops. Memory is reclaimed in bulk
   * by jpeg_mem_init() when the next decompress starts. */
  (void)cinfo; (void)object; (void)sizeofobject;
}

GLOBAL(void *)
jpeg_get_large(j_common_ptr cinfo, size_t sizeofobject)
{
  return jpeg_get_small(cinfo, sizeofobject);
}

GLOBAL(void)
jpeg_free_large(j_common_ptr cinfo, void *object, size_t sizeofobject)
{
  jpeg_free_small(cinfo, object, sizeofobject);
}

GLOBAL(size_t)
jpeg_mem_available(j_common_ptr cinfo, size_t min_bytes_needed,
                   size_t max_bytes_needed, size_t already_allocated)
{
  (void)min_bytes_needed; (void)already_allocated;
  if (cinfo->mem->max_memory_to_use) {
    if ((size_t)cinfo->mem->max_memory_to_use > already_allocated)
      return (size_t)cinfo->mem->max_memory_to_use - already_allocated;
    return 0;
  }
  size_t aligned = align_up_8(s_jpeg_offset);
  if (aligned >= s_jpeg_heap_size) return 0;
  size_t avail = s_jpeg_heap_size - aligned;
  return avail < max_bytes_needed ? avail : max_bytes_needed;
}

/* No backing store on a bare-metal target — error out if libjpeg ever asks
 * for one (jpeg_mem_available always promises "you got it" so this should
 * never be reached). */
GLOBAL(void)
jpeg_open_backing_store(j_common_ptr cinfo, backing_store_ptr info,
                        long total_bytes_needed)
{
  (void)info; (void)total_bytes_needed;
  ERREXIT(cinfo, JERR_NO_BACKING_STORE);
}

GLOBAL(long)
jpeg_mem_init(j_common_ptr cinfo)
{
  /* Reset bump pointer at start of each decompress lifecycle. libjpeg calls
   * this once during jpeg_create_decompress (and similar for compress). */
  (void)cinfo;
  s_jpeg_offset = 0;
  return 0;  /* unlimited (we'll let the static buffer's size be the cap) */
}

GLOBAL(void)
jpeg_mem_term(j_common_ptr cinfo)
{
  /* No work — bump pointer is reset on next jpeg_mem_init(). */
  (void)cinfo;
}
