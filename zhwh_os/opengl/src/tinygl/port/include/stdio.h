#ifndef TINYGL_PORT_STDIO_H
#define TINYGL_PORT_STDIO_H
#include <stdarg.h>
typedef struct tinygl_file FILE;
extern FILE *stderr;
int printf(const char *format, ...);
int fprintf(FILE *stream, const char *format, ...);
int vfprintf(FILE *stream, const char *format, va_list args);
int fputc(int ch, FILE *stream);
#endif
