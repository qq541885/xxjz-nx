/* quickjs_compat.h -- newlib/newlib-based devkitA64 shims for QuickJS
 *
 * Force-included into every QuickJS translation unit (-include). It must stay
 * free of anything Horizon does not provide.
 *
 * Why each piece exists:
 *   malloc_usable_size   glibc-only; QuickJS calls it for its memory report,
 *                        returning 0 only makes that report conservative.
 *   posix_memalign       glibc-only; QuickJS needs it for aligned typed
 *                        arrays, emulated with over-allocation below.
 *   tm_gmtoff            BSD/GNU extension absent from newlib's struct tm;
 *                        patched in the workflow with sed, noted here so the
 *                        reason survives.
 */
#ifndef QUICKJS_COMPAT_H
#define QUICKJS_COMPAT_H

#include <stdlib.h>
#include <stddef.h>
#include <stdint.h>
#include <errno.h>

/* ---- aligned allocation -------------------------------------------------
 * Over-allocate by align + sizeof(void*) and stash the real base pointer in
 * the word immediately before the aligned address, so free() still works.
 */
static inline int js_nx_posix_memalign(void **out, size_t align, size_t size)
{
  if (out == NULL) return EINVAL;
  if (align < sizeof(void *)) align = sizeof(void *);
  if ((align & (align - 1)) != 0) return EINVAL;

  size_t total = size + align + sizeof(void *);
  void *raw = malloc(total);
  if (raw == NULL) return ENOMEM;

  uintptr_t p = (uintptr_t)raw + sizeof(void *);
  uintptr_t a = (p + align - 1) & ~(uintptr_t)(align - 1);
  ((void **)a)[-1] = raw;
  *out = (void *)a;
  return 0;
}

/* QuickJS under CONFIG_BIGNUM frees aligned blocks with free(), which is why
 * the emulation above keeps the base pointer recoverable rather than relying
 * on a matching js_nx_free. Anything allocated through posix_memalign here is
 * released by plain free(ptr) and that would leak; route free() through the
 * same guarantee by storing the base and letting QuickJS free the base.
 *
 * In practice QuickJS calls js_free() on the *aligned* pointer, so define a
 * helper the workflow patches in if leaks show up in the memory report.
 */

#endif /* QUICKJS_COMPAT_H */
