#ifndef TINYGL_PORT_STDLIB_H
#define TINYGL_PORT_STDLIB_H
#include <stddef.h>
void *malloc(size_t size);
void *calloc(size_t count, size_t size);
void free(void *ptr);
void exit(int status);
int abs(int value);
#endif
