#ifndef UTIL_H
#define UTIL_H

#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <time.h>
#include <unistd.h>

static inline size_t str_len(const char *s)
{
    size_t n = 0;
    while (s[n])
        n++;
    return n;
}

static inline void mem_copy(void *d, const void *s, size_t n)
{
    char *a = d;
    const char *b = s;
    while (n--)
        *a++ = *b++;
}

static inline void mem_set(void *d, int v, size_t n)
{
    unsigned char *a = d;
    while (n--)
        *a++ = (unsigned char)v;
}

static inline char up(char c) { return (c >= 'a' && c <= 'z') ? (char)(c - 32) : c; }
static inline char low(char c) { return (c >= 'A' && c <= 'Z') ? (char)(c + 32) : c; }

static inline int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static inline int str_eq_ci(const char *a, const char *b)
{
    while (*a && low(*a) == low(*b)) {
        a++;
        b++;
    }
    return low(*a) == low(*b);
}

static inline void str_copy(char *d, size_t n, const char *s)
{
    size_t i = 0;
    if (!n)
        return;
    for (; i + 1 < n && s[i]; i++)
        d[i] = s[i];
    d[i] = 0;
}

static inline int is_alnum(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}

static inline int parse_uint(const char *s)
{
    if (!s || !*s)
        return -1;
    long v = 0;
    for (; *s; s++) {
        if (*s < '0' || *s > '9')
            return -1;
        v = v * 10 + (*s - '0');
        if (v > 100000)
            return -1;
    }
    return (int)v;
}

static inline int tokenize(char *s, char **tok, int max)
{
    int n = 0;
    while (*s && n < max) {
        while (*s == ' ' || *s == '\t' || *s == '\r' || *s == '\n')
            *s++ = 0;
        if (!*s)
            break;
        tok[n++] = s;
        while (*s && *s != ' ' && *s != '\t' && *s != '\r' && *s != '\n')
            s++;
    }
    return n;
}

static inline void out_write(int fd, const char *s, size_t n)
{
    while (n) {
        ssize_t w = write(fd, s, n);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return;
        }
        s += w;
        n -= (size_t)w;
    }
}

static inline size_t vfmt(char *out, size_t n, const char *f, va_list ap)
{
    size_t o = 0;
#define PUT(c) do { char c_ = (c); if (o + 1 < n) out[o] = c_; o++; } while (0)
    for (; *f; f++) {
        if (*f != '%') {
            PUT(*f);
            continue;
        }
        f++;
        int width = 0;
        while (*f >= '0' && *f <= '9') {
            width = width * 10 + (*f - '0');
            f++;
        }
        switch (*f) {
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s)
                s = "(null)";
            while (*s) {
                PUT(*s);
                s++;
            }
            break;
        }
        case 'c':
            PUT((char)va_arg(ap, int));
            break;
        case 'd': {
            long v = va_arg(ap, int);
            int neg = v < 0;
            unsigned long u = neg ? (unsigned long)(-v) : (unsigned long)v;
            char t[24];
            int k = 0;
            do {
                t[k++] = (char)('0' + u % 10);
                u /= 10;
            } while (u);
            for (int i = k + neg; i < width; i++)
                PUT(' ');
            if (neg)
                PUT('-');
            while (k)
                PUT(t[--k]);
            break;
        }
        case '%':
            PUT('%');
            break;
        case 0:
            f--;
            break;
        default:
            PUT('%');
            PUT(*f);
        }
    }
#undef PUT
    if (n)
        out[o < n ? o : n - 1] = 0;
    return o;
}

static inline size_t fmt(char *out, size_t n, const char *f, ...)
{
    va_list ap;
    va_start(ap, f);
    size_t r = vfmt(out, n, f, ap);
    va_end(ap);
    return r;
}

static inline void bapp(char *b, size_t n, size_t *off, const char *f, ...)
{
    if (*off + 1 >= n)
        return;
    va_list ap;
    va_start(ap, f);
    size_t w = vfmt(b + *off, n - *off, f, ap);
    va_end(ap);
    *off += w;
    if (*off > n - 1)
        *off = n - 1;
}

static inline void sleep_ms(int ms)
{
    struct timespec ts = {ms / 1000, (long)(ms % 1000) * 1000000L};
    while (nanosleep(&ts, &ts) < 0 && errno == EINTR)
        ;
}

#endif
