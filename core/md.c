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

#define NEAR 2000                              /* a mark closed further on than this is just a character */

static void plain(buf *b, char c) {
    if (c == '&') buf_puts(b, "&amp;");
    else if (c == '<') buf_puts(b, "&lt;");
    else if (c == '>') buf_puts(b, "&gt;");
    else if (c == '"') buf_puts(b, "&quot;");
    else buf_add(b, &c, 1);
}
static void all_plain(buf *b, const char *s, size_t n) { for (size_t i = 0; i < n; i++) plain(b, s[i]); }
static size_t run(const char *s, size_t n, char c) { size_t k = 0; while (k < n && s[k] == c) k++; return k; }
static bool space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r'; }
static bool word(char c) { return (c >= '0' && c <= '9') || ((c | 32) >= 'a' && (c | 32) <= 'z') || (c & 0x80); }
/* Where the next run of exactly k marks begins, or 0. In code nothing is escaped. */
static size_t closing(const char *s, size_t n, char c, size_t k) {
    if (n > NEAR) n = NEAR;
    for (size_t i = 0; i < n;) {
        size_t m = run(s + i, n - i, c), skip = 0;
        if (m == k && i && (c == '`' || (!space(s[i - 1]) && (c != '_' || i + m >= n || !word(s[i + m]))))) return i;
        if (m) { i += m; continue; }
        if (c != '`' && s[i] == '\\' && i + 1 < n) skip = 2;
        if (c != '`' && s[i] == '`') {         /* marks inside code do not count */
            size_t t = run(s + i, n - i, '`'), e = closing(s + i + t, n - i - t, '`', t);
            skip = e ? t + e + t : t;
        }
        i += skip ? skip : 1;
    }
    return 0;
}
static size_t link_to(buf *b, const char *s, size_t n) { /* s is after the [ */
    size_t t = 0, u;
    if (n > NEAR) n = NEAR;
    while (t < n && s[t] != ']' && s[t] != '[') t++;
    if (!t || t + 1 >= n || s[t] != ']' || s[t + 1] != '(') return 0;
    const char *to = s + t + 2;
    size_t left = n - t - 2;
    for (u = 0; u < left && to[u] != ')'; u++) if (space(to[u])) return 0;
    if (u == left || !((u > 7 && !strncmp(to, "http://", 7)) || (u > 8 && !strncmp(to, "https://", 8)))) return 0;
    buf_puts(b, "<a href=\"");
    all_plain(b, to, u);
    buf_puts(b, "\">");
    all_plain(b, s, t);
    buf_puts(b, "</a>");
    return t + 2 + u + 1;
}
static void inside(buf *b, const char *s, size_t n, int depth) {
    for (size_t i = 0; i < n;) {
        char c = s[i];
        size_t left = n - i, k = c == '`' || c == '*' || c == '_' ? run(s + i, left, c) : 0, e;
        if (c == '\\' && left > 1 && strchr("\\`*_[]()#+-.!|<>~{}", s[i + 1]) && s[i + 1]) { plain(b, s[i + 1]); i += 2; continue; }
        if (c == '`' && (e = closing(s + i + k, left - k, c, k))) {
            buf_puts(b, "<tt>");
            all_plain(b, s + i + k, e);
            buf_puts(b, "</tt>");
            i += k + e + k;
            continue;
        }
        if (k && c != '`' && k <= 3 && depth < 6 && k < left && !space(s[i + k]) && !(c == '_' && i && word(s[i - 1])) && (e = closing(s + i + k, left - k, c, k))) {
            buf_puts(b, k == 1 ? "<i>" : k == 2 ? "<b>" : "<b><i>");
            inside(b, s + i + k, e, depth + 1);
            buf_puts(b, k == 1 ? "</i>" : k == 2 ? "</b>" : "</i></b>");
            i += k + e + k;
            continue;
        }
        if (c == '[' && (e = link_to(b, s + i + 1, left - 1))) { i += 1 + e; continue; }
        if (!k) k = 1;
        all_plain(b, s + i, k);
        i += k;
    }
}
char *md_markup(const char *s, size_t n) {
    buf b = {0};
    inside(&b, s, n, 0);
    return b.p ? buf_take(&b) : xstrdup("");
}
