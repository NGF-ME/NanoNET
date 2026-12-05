/* nano7 mini libc — stdio over eyalroz/printf; console output goes to the log. */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include "nano_os.h"

#define PRINTF_SUPPORT_DECIMAL_SPECIFIERS 1
#define PRINTF_SUPPORT_EXPONENTIAL_SPECIFIERS 1
#define PRINTF_SUPPORT_WRITEBACK_SPECIFIER 0
#define PRINTF_ALIAS_STANDARD_FUNCTION_NAMES_HARD 0
#define PRINTF_ALIAS_STANDARD_FUNCTION_NAMES_SOFT 0
#define printf_ nano_printf_unused
#define vprintf_ nano_vprintf_unused
#include "printf/printf.c"     /* third_party/printf/src (eyalroz/printf) */
#undef printf_
#undef vprintf_

struct nano_file { int fd; };
static struct nano_file s_out = { 1 }, s_err = { 2 };
FILE *const stdout = &s_out;
FILE *const stderr = &s_err;

void putchar_(char c) { nano_log_write(&c, 1); }

int snprintf(char *buf, size_t n, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    int r = vsnprintf_(buf, n, fmt, ap);
    va_end(ap);
    return r;
}
int vsnprintf(char *buf, size_t n, const char *fmt, va_list ap) { return vsnprintf_(buf, n, fmt, ap); }
int sprintf(char *buf, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    int r = vsnprintf_(buf, (size_t)0x7fffffff, fmt, ap);
    va_end(ap);
    return r;
}
int vsprintf(char *buf, const char *fmt, va_list ap) { return vsnprintf_(buf, (size_t)0x7fffffff, fmt, ap); }

int vprintf(const char *fmt, va_list ap)
{
    char line[256];
    int n = vsnprintf_(line, sizeof line, fmt, ap);
    if (n > (int)sizeof line - 1) n = (int)sizeof line - 1;
    if (n > 0) nano_log_write(line, (uint32_t)n);
    return n;
}
int printf(const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    int r = vprintf(fmt, ap);
    va_end(ap);
    return r;
}
int vfprintf(FILE *f, const char *fmt, va_list ap) { (void)f; return vprintf(fmt, ap); }
int fprintf(FILE *f, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    int r = vfprintf(f, fmt, ap);
    va_end(ap);
    return r;
}
int puts(const char *s) { nano_log_write(s, (uint32_t)strlen(s)); nano_log_write("\n", 1); return 0; }
int putchar(int c) { char ch = (char)c; nano_log_write(&ch, 1); return c; }
int fflush(FILE *f) { (void)f; return 0; }

/* Minimal sscanf: %d %u %x %ld %lu %lx %s %c and literals; enough for the
   protocol parsing this project does. */
int sscanf(const char *s, const char *fmt, ...)
{
    va_list ap; va_start(ap, fmt);
    int n = 0;
    while (*fmt) {
        if (*fmt == ' ') { while (*s == ' ' || *s == '\t') s++; fmt++; continue; }
        if (*fmt != '%') { if (*s != *fmt) break; s++; fmt++; continue; }
        fmt++;
        int lng = 0, width = 0;
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + (*fmt++ - '0');
        while (*fmt == 'l') { lng++; fmt++; }
        char conv = *fmt++;
        if (conv == 'c') { *va_arg(ap, char *) = *s++; n++; continue; }
        while (*s == ' ') s++;
        if (conv == 's') {
            char *o = va_arg(ap, char *);
            if (!*s) break;
            int k = 0;
            while (*s && *s != ' ' && (!width || k < width)) { *o++ = *s++; k++; }
            *o = 0; n++; continue;
        }
        char *end;
        unsigned long long v = strtoull(s, &end, conv == 'x' ? 16 : 10);
        if (end == s) break;
        s = end;
        if (lng >= 2) *va_arg(ap, long long *) = (long long)v;
        else if (lng) *va_arg(ap, long *) = (long)v;
        else *va_arg(ap, int *) = (int)v;
        n++;
    }
    va_end(ap);
    return n;
}
