/* nano7 mini libc — stdlib.h */
#ifndef NANO_STDLIB_H
#define NANO_STDLIB_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
#define EXIT_SUCCESS 0
#define EXIT_FAILURE 1
#define RAND_MAX 0x7fffffff
void  *malloc(size_t n);
void  *calloc(size_t n, size_t sz);
void  *realloc(void *p, size_t n);
void   free(void *p);
int    abs(int x);
long   labs(long x);
long long llabs(long long x);
int    atoi(const char *s);
long   atol(const char *s);
long long atoll(const char *s);
long   strtol(const char *s, char **end, int base);
unsigned long strtoul(const char *s, char **end, int base);
long long strtoll(const char *s, char **end, int base);
unsigned long long strtoull(const char *s, char **end, int base);
double strtod(const char *s, char **end);
double atof(const char *s);
int    rand(void);
void   srand(unsigned seed);
void   qsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *));
void  *bsearch(const void *key, const void *base, size_t n, size_t sz,
               int (*cmp)(const void *, const void *));
void   abort(void) __attribute__((noreturn));
void   exit(int code) __attribute__((noreturn));
char  *getenv(const char *name);
/* nano7 extensions */
int   nano_malloc_init_pool(void *mem, unsigned long bytes);
void  nano_malloc_stats(unsigned long *used, unsigned long *peak, int *pools);
void  nano_malloc_release_all(void);
unsigned long nano_malloc_trim(void);   /* free pools back to the OS; bytes returned */
#ifdef __cplusplus
}
#endif
#endif
