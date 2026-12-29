#include "loop.h"
#include <string.h>

#define PERIOD_MAX 4000
#define WINDOW 6000

static bool ends(char c) { return c == '.' || c == '!' || c == '?' || c == '\n'; }
static size_t whole(const char *s, size_t n, size_t i) { while (i < n && ((unsigned char)s[i] & 0xC0) == 0x80) i++; return i; }

size_t loop_cut(const char *s, size_t n, bool answer) {
    /* The same block over and over, with no gaps. */
    for (size_t p = 1; p <= PERIOD_MAX; p++) {
        size_t span = p * (answer ? 8 : 3), least = answer ? 3000 : p <= 8 ? 800 : 400;
        if (span < least) span = least;
        if (span > n) { if (p * 3 > n) break; continue; }
        const char *t = s + n - span;
        if (memcmp(t, t + p, span - p)) continue;
        size_t from = n - span;
        while (from && s[from - 1] == s[from - 1 + p]) from--;
        return whole(s, n, from + p);
    }
    /* The same sentence coming back between others: "Wait, ..." */
    if (answer || !n || !ends(s[n - 1])) return 0;
    size_t end = n, start, low = n > WINDOW ? n - WINDOW : 0, first = 0;
    while (end > low && (ends(s[end - 1]) || s[end - 1] == ' ')) end--;
    for (start = end; start > low && !ends(s[start - 1]); start--) {}
    while (start < end && s[start] == ' ') start++;
    size_t len = end - start;
    if (len < 40) return 0;
    int count = 0;
    for (const char *q = s + low; (q = memmem(q, (size_t)(s + n - q), s + start, len)); q += len)
        if (!count++) first = (size_t)(q - s) + len;
    return count >= 5 ? whole(s, n, first) : 0;
}
