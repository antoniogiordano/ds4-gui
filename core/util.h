/* Growable buffers, UTF-8 and a small JSON reader. Out of memory aborts. */
#ifndef UTIL_H
#define UTIL_H
#include <stdbool.h>
#include <stddef.h>

#define ERR_MAX 512

typedef struct { char *p; size_t len, cap; } buf;
void buf_add(buf *b, const void *data, size_t n);
void buf_puts(buf *b, const char *s);
void buf_printf(buf *b, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void buf_json(buf *b, const char *s);          /* quoted and escaped */
void buf_base64(buf *b, const void *data, size_t n);
bool buf_unbase64(buf *b, const char *s);
const char *buf_str(const buf *b);             /* never NULL */
char *buf_take(buf *b);                        /* caller frees */
void buf_free(buf *b);

void *xcalloc(size_t n, size_t size);
void *xrealloc(void *p, size_t size);
char *xstrdup(const char *s);

/* Length of the valid UTF-8 sequence at s, or 0. */
size_t utf8_seq(const char *s, size_t n);
/* Copy as valid UTF-8 without NULs: bad bytes become U+FFFD. */
char *utf8_clean(const char *s, size_t n);

typedef enum { JSON_NULL, JSON_BOOL, JSON_NUM, JSON_STR, JSON_ARR, JSON_OBJ } json_type;
typedef struct json {
    json_type type;
    double num;                                /* also the bool value */
    char *str, *key;
    struct json *child, *next;
} json;
json *json_parse(const char *s);               /* NULL if invalid */
void json_free(json *j);
/* Lookups accept NULL, so paths can be chained. */
const json *json_get(const json *obj, const char *key);
const json *json_first(const json *arr);
const char *json_str(const json *j);           /* NULL unless a string */
void json_write(buf *b, const json *j);          /* the opposite of json_parse; NULL is {} */
double json_num(const json *j, double def);
#endif
