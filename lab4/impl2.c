#include <math.h>
#include "contracts.h"

float sin_integral(float a, float b, float e) {
    if (!isfinite(a) || !isfinite(b) || !isfinite(e) || e <= 0) return NAN;
    double sign = 1, l = a, r = b;
    if (l > r) { l = b; r = a; sign = -1; }
    double count = ceil((r - l) / e);
    if (count > 1e8) return NAN;
    long n = (long)count;
    double sum = 0;
    for (long i = 0; i < n; i++) {
        double x = l + i * (double)e;
        double h = (i == n - 1) ? r - x : e;
        sum += (sin(x) + sin(x + h)) / 2 * h;
    }
    return (float)(sign * sum);
}

float area(float a, float b) {
    if (!isfinite(a) || !isfinite(b) || a <= 0 || b <= 0) return NAN;
    return a * b / 2;
}
