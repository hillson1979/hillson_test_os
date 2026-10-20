/* zhwh_os adaptation of TinyGL's allocator from the copied core.
 * TinyGL's original source remains intact under opengl/tinygl. */
#include "zgl.h"

extern void *sbrk(int increment);

void *gl_malloc(int size) {
  void *p;
  if (size <= 0) return NULL;
  p = sbrk((size + 15) & ~15);
  return p == (void *)-1 ? NULL : p;
}

void *gl_zalloc(int size) {
  unsigned char *p = (unsigned char *)gl_malloc(size);
  int i;
  if (!p) return NULL;
  for (i = 0; i < size; ++i) p[i] = 0;
  return p;
}

/* Process teardown reclaims the sbrk arena; no free syscall exists yet. */
void gl_free(void *p) { (void)p; }
