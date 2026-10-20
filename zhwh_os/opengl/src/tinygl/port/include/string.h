#ifndef TINYGL_PORT_STRING_H
#define TINYGL_PORT_STRING_H
#include <stddef.h>
void *memcpy(void *dst, const void *src, size_t count);
void *memset(void *dst, int value, size_t count);
int memcmp(const void *a, const void *b, size_t count);
size_t strlen(const char *s);
#endif
