#ifndef COMMON_H
#define COMMON_H

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef float (*sin_integral_fn)(float, float, float);
typedef float (*area_fn)(float, float);

static inline void write_str(int fd, const char *s) {
    size_t len = strlen(s);
    while (len > 0) {
        ssize_t n = write(fd, s, len);
        if (n == -1) {
            if (errno == EINTR) continue;
            _exit(EXIT_FAILURE);
        }
        s += n;
        len -= (size_t)n;
    }
}

static inline int read_line(char *line, size_t size) {
    size_t len = 0;
    int got = 0, too_long = 0;
    char c;
    for (;;) {
        ssize_t n = read(STDIN_FILENO, &c, 1);
        if (n == -1) {
            if (errno == EINTR) continue;
            write_str(STDERR_FILENO, "Ошибка чтения\n");
            _exit(EXIT_FAILURE);
        }
        if (n == 0) break;
        got = 1;
        if (c == '\n') break;
        if (len + 1 < size) line[len++] = c;
        else too_long = 1;
    }
    line[too_long ? 0 : len] = '\0';
    return got;
}

static inline int parse_args(const char *line, float *values, int max) {
    int count = 0;
    while (*line != '\0') {
        if (isspace((unsigned char)*line)) {
            line++;
            continue;
        }
        char *end;
        float v = strtof(line, &end);
        if (end == line || (*end != '\0' && !isspace((unsigned char)*end)) || count == max)
            return -1;
        values[count++] = v;
        line = end;
    }
    return count;
}

static inline void print_result(float r) {
    if (isnan(r)) {
        write_str(STDOUT_FILENO, "Ошибка: недопустимые аргументы\n");
        return;
    }
    if (!isfinite(r) || fabsf(r) >= 1e12f) {
        write_str(STDOUT_FILENO, "Ошибка: результат слишком большой\n");
        return;
    }
    long long scaled = llround(fabs((double)r) * 1e6);
    char buf[32];
    char *p = buf + sizeof buf - 1;
    *p = '\0';
    *--p = '\n';
    for (int i = 0; i < 6; i++) {
        *--p = (char)('0' + scaled % 10);
        scaled /= 10;
    }
    *--p = '.';
    do {
        *--p = (char)('0' + scaled % 10);
        scaled /= 10;
    } while (scaled > 0);
    if (signbit(r)) *--p = '-';
    write_str(STDOUT_FILENO, "Результат: ");
    write_str(STDOUT_FILENO, p);
}

static inline void run_command(const char *line, sin_integral_fn f1, area_fn f2) {
    char *end;
    long cmd = strtol(line, &end, 10);
    if (end == line || (*end != '\0' && !isspace((unsigned char)*end)) || (cmd != 1 && cmd != 2)) {
        write_str(STDOUT_FILENO, "Неизвестная команда\n");
        return;
    }
    float v[3];
    int count = parse_args(end, v, 3);
    if (cmd == 1) {
        if (count == 3) print_result(f1(v[0], v[1], v[2]));
        else write_str(STDOUT_FILENO, "Формат: 1 a b e\n");
    } else {
        if (count == 2) print_result(f2(v[0], v[1]));
        else write_str(STDOUT_FILENO, "Формат: 2 a b\n");
    }
}

#endif
