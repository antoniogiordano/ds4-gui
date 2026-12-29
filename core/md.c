#include "md.h"
#include <string.h>

static size_t line_len(const char *s) { return strcspn(s, "\n"); }

bool md_next(const char **pp, md_block *b) {
    const char *p = *pp;
    if (!*p) return false;
    size_t n = line_len(p), in = strspn(p, " "), ticks = strspn(p + in, "`");
    if (ticks >= 3 && !memchr(p + in + ticks, '`', n - in - ticks)) {
        const char *s = p + n + (p[n] == '\n'), *e = s;
        for (;;) {                             /* an open fence runs to the end: it is still streaming */
            if (!*e) { *pp = e; break; }
            size_t m = line_len(e), k = strspn(e, " "), t = strspn(e + k, "`");
            const char *next = e + m + (e[m] == '\n');
            if (t >= ticks && k + t + strspn(e + k + t, " \r") == m) { *pp = next; break; }
            e = next;
        }
        size_t len = (size_t)(e - s);
        *b = (md_block){MD_CODE, s, len && s[len - 1] == '\n' ? len - 1 : len};
        return true;
    }
    *pp = p + n + (p[n] == '\n');
    size_t hashes = strspn(p, "#");
    if (hashes && hashes <= 6 && p[hashes] == ' ') *b = (md_block){MD_HEADING, p + hashes + 1, n - hashes - 1};
    else if (n > in + 1 && strchr("-*+", p[in]) && p[in + 1] == ' ') *b = (md_block){MD_BULLET, p + in + 2, n - in - 2};
    else if (n && p[in] == '|') *b = (md_block){MD_TABLE, p, n};
    else *b = (md_block){MD_TEXT, p, n};
    return true;
}
