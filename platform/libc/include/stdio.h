/* nano7 mini libc — stdio.h (formatting only; no FILE I/O) */
#ifndef NANO_STDIO_H
#define NANO_STDIO_H
#include <stddef.h>
#include <stdarg.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct nano_file FILE;
extern FILE *const stdout;
extern FILE *const stderr;
#define EOF (-1)
int snprintf(char *buf, size_t n, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
int sprintf(char *buf, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
int vsprintf(char *buf, const char *fmt, va_list ap);
/* printf/fprintf go to the nano log ring (see nano_log in os.h). */
int printf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int vprintf(const char *fmt, va_list ap);
int fprintf(FILE *f, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
int vfprintf(FILE *f, const char *fmt, va_list ap);
int puts(const char *s);
int putchar(int c);
int fflush(FILE *f);
int sscanf(const char *s, const char *fmt, ...);
#ifdef __cplusplus
}
#endif
#endif
