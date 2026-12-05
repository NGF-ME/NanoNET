/* nano7 mini libc — stdlib odds and ends. */
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <time.h>
#include "nano_os.h"

int errno;

int abs(int x) { return x < 0 ? -x : x; }
long labs(long x) { return x < 0 ? -x : x; }
long long llabs(long long x) { return x < 0 ? -x : x; }

unsigned long long strtoull(const char *s, char **end, int base)
{
    const char *p = s;
    unsigned long long v = 0;
    int neg = 0, any = 0;
    while (isspace((unsigned char)*p)) p++;
    if (*p == '+' || *p == '-') neg = (*p++ == '-');
    if ((base == 0 || base == 16) && p[0] == '0' && (p[1] == 'x' || p[1] == 'X') && isxdigit((unsigned char)p[2])) {
        p += 2; base = 16;
    } else if (base == 0) base = (*p == '0') ? 8 : 10;
    for (;; p++) {
        int c = (unsigned char)*p, d;
        if (isdigit(c)) d = c - '0';
        else if (isalpha(c)) d = tolower(c) - 'a' + 10;
        else break;
        if (d >= base) break;
        v = v * (unsigned)base + (unsigned)d;
        any = 1;
    }
    if (end) *end = (char *)(any ? p : s);
    return neg ? (unsigned long long)(-(long long)v) : v;
}

long long strtoll(const char *s, char **end, int base) { return (long long)strtoull(s, end, base); }
unsigned long strtoul(const char *s, char **end, int base) { return (unsigned long)strtoull(s, end, base); }
long strtol(const char *s, char **end, int base)
{
    long long v = (long long)strtoull(s, end, base);
    if (v > LONG_MAX) { errno = ERANGE; return LONG_MAX; }
    if (v < LONG_MIN) { errno = ERANGE; return LONG_MIN; }
    return (long)v;
}
int atoi(const char *s) { return (int)strtol(s, NULL, 10); }
long atol(const char *s) { return strtol(s, NULL, 10); }
long long atoll(const char *s) { return strtoll(s, NULL, 10); }

double strtod(const char *s, char **end)
{
    const char *p = s;
    double v = 0, scale = 1;
    int neg = 0, any = 0;
    while (isspace((unsigned char)*p)) p++;
    if (*p == '+' || *p == '-') neg = (*p++ == '-');
    while (isdigit((unsigned char)*p)) { v = v * 10 + (*p++ - '0'); any = 1; }
    if (*p == '.') {
        p++;
        while (isdigit((unsigned char)*p)) { scale /= 10; v += (*p++ - '0') * scale; any = 1; }
    }
    if (any && (*p == 'e' || *p == 'E')) {
        const char *q = p + 1;
        int eneg = 0, e = 0;
        if (*q == '+' || *q == '-') eneg = (*q++ == '-');
        if (isdigit((unsigned char)*q)) {
            while (isdigit((unsigned char)*q)) e = e * 10 + (*q++ - '0');
            while (e--) v = eneg ? v / 10 : v * 10;
            p = q;
        }
    }
    if (end) *end = (char *)(any ? p : s);
    return neg ? -v : v;
}
double atof(const char *s) { return strtod(s, NULL); }

static uint32_t s_rand = 0x12345678u;
int rand(void)
{
    s_rand ^= s_rand << 13; s_rand ^= s_rand >> 17; s_rand ^= s_rand << 5;
    return (int)(s_rand & RAND_MAX);
}
void srand(unsigned seed) { s_rand = seed ? seed : 1; }

static void swap_bytes(char *a, char *b, size_t n)
{
    while (n--) { char t = *a; *a++ = *b; *b++ = t; }
}

/* Shell sort: small, iterative, no recursion depth to worry about. */
void qsort(void *base, size_t n, size_t sz, int (*cmp)(const void *, const void *))
{
    char *b = base;
    for (size_t gap = n / 2; gap > 0; gap /= 2)
        for (size_t i = gap; i < n; i++)
            for (size_t j = i; j >= gap && cmp(b + (j - gap) * sz, b + j * sz) > 0; j -= gap)
                swap_bytes(b + (j - gap) * sz, b + j * sz, sz);
}

void *bsearch(const void *key, const void *base, size_t n, size_t sz,
              int (*cmp)(const void *, const void *))
{
    const char *b = base;
    size_t lo = 0, hi = n;
    while (lo < hi) {
        size_t mid = (lo + hi) / 2;
        int c = cmp(key, b + mid * sz);
        if (c == 0) return (void *)(b + mid * sz);
        if (c < 0) hi = mid; else lo = mid + 1;
    }
    return NULL;
}

void abort(void)
{
    nano_log("abort()");
    for (;;) nano_sleep_ms(1000);
}

void exit(int code)
{
    nano_log("exit(%d)", code);
    for (;;) nano_sleep_ms(1000);
}

char *getenv(const char *name) { (void)name; return NULL; }

void nano_assert_fail(const char *expr, const char *file, int line)
{
    nano_log("ASSERT %s at %s:%d", expr, file, line);
    for (;;) nano_sleep_ms(1000);
}

/* ---- time: wall clock from the RTC, offset applied by nano_time_set ---- */
static time_t s_epoch_offset;   /* unix seconds at uptime 0, once known */

void nano_time_set(time_t unix_now) { s_epoch_offset = unix_now - (time_t)(nano_us64() / 1000000u); }

time_t time(time_t *t)
{
    time_t v = s_epoch_offset + (time_t)(nano_us64() / 1000000u);
    if (t) *t = v;
    return v;
}

clock_t clock(void) { return (clock_t)nano_ms(); }

static int is_leap(int y) { return (y % 4 == 0 && y % 100 != 0) || y % 400 == 0; }
static const int s_mdays[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };

time_t timegm(struct tm *tm)
{
    long long days = 0;
    int y = tm->tm_year + 1900;
    for (int i = 1970; i < y; i++) days += is_leap(i) ? 366 : 365;
    for (int m = 0; m < tm->tm_mon; m++) days += s_mdays[m] + (m == 1 && is_leap(y));
    days += tm->tm_mday - 1;
    return ((days * 24 + tm->tm_hour) * 60 + tm->tm_min) * 60 + tm->tm_sec;
}
time_t mktime(struct tm *tm) { return timegm(tm); }

struct tm *gmtime_r(const time_t *t, struct tm *out)
{
    long long s = *t, days = s / 86400;
    long rem = (long)(s % 86400);
    if (rem < 0) { rem += 86400; days--; }
    out->tm_hour = (int)(rem / 3600); out->tm_min = (int)(rem % 3600 / 60); out->tm_sec = (int)(rem % 60);
    out->tm_wday = (int)((days + 4) % 7);
    int y = 1970;
    for (;;) {
        int yd = is_leap(y) ? 366 : 365;
        if (days < yd) break;
        days -= yd; y++;
    }
    out->tm_year = y - 1900;
    out->tm_yday = (int)days;
    int m = 0;
    while (days >= s_mdays[m] + (m == 1 && is_leap(y))) { days -= s_mdays[m] + (m == 1 && is_leap(y)); m++; }
    out->tm_mon = m;
    out->tm_mday = (int)days + 1;
    out->tm_isdst = 0;
    return out;
}

struct tm *gmtime(const time_t *t) { static struct tm tm; return gmtime_r(t, &tm); }
