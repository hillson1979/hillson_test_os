/* Minimal freestanding libc/libm symbols required by the TinyGL core. */
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>

FILE *stderr;

int fprintf(FILE *stream, const char *format, ...) {
    (void)stream; (void)format;
    return 0;
}

int vfprintf(FILE *stream, const char *format, va_list args) {
    (void)stream; (void)format; (void)args;
    return 0;
}

int fputc(int ch, FILE *stream) { (void)stream; return ch; }

int abs(int value) { return value < 0 ? -value : value; }

double sin(double value) {
    double result;
    __asm__ volatile ("fldl %1; fsin; fstpl %0" : "=m"(result) : "m"(value));
    return result;
}

double cos(double value) {
    double result;
    __asm__ volatile ("fldl %1; fcos; fstpl %0" : "=m"(result) : "m"(value));
    return result;
}

double sqrt(double value) {
    double result;
    __asm__ volatile ("fldl %1; fsqrt; fstpl %0" : "=m"(result) : "m"(value));
    return result;
}

double fabs(double value) { return value < 0.0 ? -value : value; }

double floor(double value) {
    int whole = (int)value;
    return (double)whole > value ? (double)(whole - 1) : (double)whole;
}

double pow(double base, double exponent) {
    int count, i;
    double result = 1.0;
    if (exponent < 0.0) {
        if (base == 0.0) return 0.0;
        return 1.0 / pow(base, -exponent);
    }
    count = (int)(exponent + 0.5);
    if (count > 1024) count = 1024;
    for (i = 0; i < count; ++i) result *= base;
    return result;
}
