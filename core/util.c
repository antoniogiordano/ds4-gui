#include "util.h"
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void *xrealloc(void *p, size_t size) {
    p = realloc(p, size ? size : 1);
    if (!p) abort();
    return p;
}
void *xcalloc(size_t n, size_t size) {
    void *p = calloc(n ? n : 1, size ? size : 1);
    if (!p) abort();
    return p;
}
char *xstrdup(const char *s) {
    size_t n = strlen(s) + 1;
    return memcpy(xrealloc(NULL, n), s, n);
}

static void reserve(buf *b, size_t extra) {
    if (extra > SIZE_MAX / 2 - b->len) abort();
    size_t need = b->len + extra + 1;
    if (need <= b->cap) return;
    size_t cap = b->cap ? b->cap : 64;
    while (cap < need) cap *= 2;
    b->p = xrealloc(b->p, cap);
    b->cap = cap;
    b->p[b->len] = 0;                          /* a string even before the first add */
}
void buf_add(buf *b, const void *data, size_t n) {
    reserve(b, n);
    if (n) memcpy(b->p + b->len, data, n);
    b->len += n;
    b->p[b->len] = 0;
}
void buf_puts(buf *b, const char *s) { buf_add(b, s, strlen(s)); }
void buf_printf(buf *b, const char *fmt, ...) {
    va_list ap, copy;
    va_start(ap, fmt);
    va_copy(copy, ap);
    int n = vsnprintf(NULL, 0, fmt, copy);
    va_end(copy);
    if (n < 0) abort();
    reserve(b, (size_t)n);
    vsnprintf(b->p + b->len, (size_t)n + 1, fmt, ap);
    va_end(ap);
    b->len += (size_t)n;
}
const char *buf_str(const buf *b) { return b->p ? b->p : ""; }
char *buf_take(buf *b) {
    char *p = b->p ? b->p : xstrdup("");
    *b = (buf){0};
    return p;
}
void buf_free(buf *b) { free(b->p); *b = (buf){0}; }

void buf_json(buf *b, const char *s) {
    size_t n = strlen(s);
    reserve(b, n + 2);
    buf_add(b, "\"", 1);
    for (size_t i = 0; i < n;) {
        size_t run = i;                        /* copy plain stretches at once */
        while (run < n && (unsigned char)s[run] >= 0x20 && (unsigned char)s[run] < 0x80 &&
               s[run] != '"' && s[run] != '\\') run++;
        if (run > i) { buf_add(b, s + i, run - i); i = run; continue; }
        unsigned char c = (unsigned char)s[i];
        size_t seq;
        if (c == '"' || c == '\\') { char e[2] = {'\\', (char)c}; buf_add(b, e, 2); i++; }
        else if (c == '\n') { buf_add(b, "\\n", 2); i++; }
        else if (c < 0x20) { buf_printf(b, "\\u%04x", c); i++; }
        else if ((seq = utf8_seq(s + i, n - i))) { buf_add(b, s + i, seq); i += seq; }
        else { buf_puts(b, "\xef\xbf\xbd"); i++; }
    }
    buf_add(b, "\"", 1);
}

void buf_base64(buf *b, const void *data, size_t n) {
    static const char t[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    const unsigned char *d = data;
    reserve(b, (n + 2) / 3 * 4);
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)d[i] << 16;
        if (i + 1 < n) v |= (uint32_t)d[i + 1] << 8;
        if (i + 2 < n) v |= d[i + 2];
        char q[4] = {t[v >> 18], t[v >> 12 & 63], i + 1 < n ? t[v >> 6 & 63] : '=', i + 2 < n ? t[v & 63] : '='};
        buf_add(b, q, 4);
    }
}

bool buf_unbase64(buf *b, const char *s) {
    size_t n = strlen(s), pad = n > 1 && s[n - 1] == '=' ? 1 + (s[n - 2] == '=') : 0;
    if (n % 4) return false;
    reserve(b, n / 4 * 3);
    for (size_t i = 0; i < n; i += 4) {
        uint32_t v = 0;
        for (size_t k = i; k < i + 4; k++) {
            char c = s[k];
            int d = c >= 'A' && c <= 'Z' ? c - 'A' : c >= 'a' && c <= 'z' ? c - 'a' + 26 : c >= '0' && c <= '9' ? c - '0' + 52
                : c == '+' ? 62 : c == '/' ? 63 : k >= n - pad ? 0 : -1;
            if (d < 0) return false;
            v = v << 6 | (uint32_t)d;
        }
        char o[3] = {(char)(v >> 16), (char)(v >> 8), (char)v};
        buf_add(b, o, i + 4 == n ? 3 - pad : 3);
    }
    return true;
}

size_t utf8_seq(const char *str, size_t n) {
    const unsigned char *s = (const unsigned char *)str;
    if (!n) return 0;
    if (s[0] < 0x80) return 1;
    size_t len = s[0] >= 0xf0 ? 4 : s[0] >= 0xe0 ? 3 : 2;
    if (s[0] < 0xc2 || s[0] > 0xf4 || len > n) return 0;
    for (size_t i = 1; i < len; i++) if ((s[i] & 0xc0) != 0x80) return 0;
    if ((s[0] == 0xe0 && s[1] < 0xa0) || (s[0] == 0xed && s[1] > 0x9f) ||
        (s[0] == 0xf0 && s[1] < 0x90) || (s[0] == 0xf4 && s[1] > 0x8f)) return 0;
    return len;
}
char *utf8_clean(const char *s, size_t n) {
    buf b = {0};
    reserve(&b, n);
    for (size_t i = 0; i < n;) {
        size_t seq = s[i] ? utf8_seq(s + i, n - i) : 0;
        if (seq) { buf_add(&b, s + i, seq); i += seq; }
        else { buf_puts(&b, "\xef\xbf\xbd"); i++; }
    }
    return buf_take(&b);
}

/* ---- JSON ---- */

static void ws(const char **p) { while (**p == ' ' || **p == '\n' || **p == '\r' || **p == '\t') (*p)++; }

static int hex4(const char *p) {
    int v = 0;
    for (int i = 0; i < 4; i++) {
        char c = p[i];
        int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
        if (d < 0) return -1;                  /* also stops at the final NUL */
        v = v * 16 + d;
    }
    return v;
}
static void put_utf8(buf *b, uint32_t c) {
    char o[4];
    size_t n = 0;
    if (c == 0 || (c >= 0xd800 && c < 0xe000)) c = 0xfffd;
    if (c < 0x80) o[n++] = (char)c;
    else if (c < 0x800) { o[n++] = (char)(0xc0 | c >> 6); o[n++] = (char)(0x80 | (c & 63)); }
    else if (c < 0x10000) { o[n++] = (char)(0xe0 | c >> 12); o[n++] = (char)(0x80 | (c >> 6 & 63)); o[n++] = (char)(0x80 | (c & 63)); }
    else { o[n++] = (char)(0xf0 | c >> 18); o[n++] = (char)(0x80 | (c >> 12 & 63)); o[n++] = (char)(0x80 | (c >> 6 & 63)); o[n++] = (char)(0x80 | (c & 63)); }
    buf_add(b, o, n);
}
static char *string(const char **pp) {
    const char *p = *pp;
    buf b = {0};
    if (*p++ != '"') return NULL;
    while (*p != '"') {
        size_t run = strcspn(p, "\"\\");
        buf_add(&b, p, run);
        p += run;
        if (!*p) goto bad;
        if (*p == '"') break;
        p++;
        switch (*p) {
        case 'n': buf_add(&b, "\n", 1); break;
        case 't': buf_add(&b, "\t", 1); break;
        case 'r': buf_add(&b, "\r", 1); break;
        case 'b': buf_add(&b, "\b", 1); break;
        case 'f': buf_add(&b, "\f", 1); break;
        case '"': case '\\': case '/': buf_add(&b, p, 1); break;
        case 'u': {
            int hi = hex4(p + 1), lo;
            if (hi < 0) goto bad;
            p += 4;
            if (hi >= 0xd800 && hi < 0xdc00 && p[1] == '\\' && p[2] == 'u' && (lo = hex4(p + 3)) >= 0xdc00 && lo < 0xe000) {
                put_utf8(&b, 0x10000 + ((uint32_t)(hi - 0xd800) << 10) + (uint32_t)(lo - 0xdc00));
                p += 6;
            } else put_utf8(&b, (uint32_t)hi);
            break;
        }
        default: goto bad;
        }
        p++;
    }
    *pp = p + 1;
    return buf_take(&b);
bad:
    buf_free(&b);
    return NULL;
}
static json *value(const char **pp, int depth) {
    if (depth > 64) return NULL;
    ws(pp);
    const char *p = *pp;
    json *j = xcalloc(1, sizeof *j);
    if (*p == '{' || *p == '[') {
        char close = *p == '{' ? '}' : ']';
        j->type = *p == '{' ? JSON_OBJ : JSON_ARR;
        json **tail = &j->child;
        p++;
        ws(&p);
        if (*p == close) p++;
        else for (;;) {
            char *key = NULL;
            ws(&p);
            if (j->type == JSON_OBJ) {
                if (!(key = string(&p))) goto bad;
                ws(&p);
                if (*p++ != ':') { free(key); goto bad; }
            }
            json *v = value(&p, depth + 1);
            if (!v) { free(key); goto bad; }
            v->key = key;
            *tail = v;
            tail = &v->next;
            ws(&p);
            if (*p == ',') { p++; continue; }
            if (*p++ == close) break;
            goto bad;
        }
    } else if (*p == '"') {
        j->type = JSON_STR;
        if (!(j->str = string(&p))) goto bad;
    } else if (!strncmp(p, "true", 4)) { j->type = JSON_BOOL; j->num = 1; p += 4; }
    else if (!strncmp(p, "false", 5)) { j->type = JSON_BOOL; p += 5; }
    else if (!strncmp(p, "null", 4)) p += 4;
    else if (*p == '-' || (*p >= '0' && *p <= '9')) {
        char *end;
        j->type = JSON_NUM;
        j->num = strtod(p, &end);
        if (end == p) goto bad;
        p = end;
    } else goto bad;
    *pp = p;
    return j;
bad:
    json_free(j);
    return NULL;
}
json *json_parse(const char *s) {
    json *j = value(&s, 0);
    ws(&s);
    if (j && *s) { json_free(j); return NULL; }
    return j;
}
void json_free(json *j) {
    while (j) {
        json *next = j->next;
        json_free(j->child);
        free(j->str);
        free(j->key);
        free(j);
        j = next;
    }
}
const json *json_get(const json *o, const char *key) {
    if (!o || o->type != JSON_OBJ) return NULL;
    for (const json *c = o->child; c; c = c->next) if (!strcmp(c->key, key)) return c;
    return NULL;
}
const json *json_first(const json *a) { return a && a->type == JSON_ARR ? a->child : NULL; }
const char *json_str(const json *j) { return j && j->type == JSON_STR ? j->str : NULL; }
double json_num(const json *j, double def) { return j && j->type == JSON_NUM ? j->num : def; }
void json_write(buf *b, const json *j) {
    if (!j) { buf_puts(b, "{}"); return; }
    switch (j->type) {
    case JSON_NULL: buf_puts(b, "null"); break;
    case JSON_BOOL: buf_puts(b, j->num ? "true" : "false"); break;
    case JSON_NUM: buf_printf(b, "%.17g", j->num); break;
    case JSON_STR: buf_json(b, j->str); break;
    case JSON_ARR: case JSON_OBJ:
        buf_puts(b, j->type == JSON_ARR ? "[" : "{");
        for (const json *c = j->child; c; c = c->next) {
            if (c != j->child) buf_puts(b, ",");
            if (j->type == JSON_OBJ) { buf_json(b, c->key); buf_puts(b, ":"); }
            json_write(b, c);
        }
        buf_puts(b, j->type == JSON_ARR ? "]" : "}");
    }
}
