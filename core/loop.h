/* Noticing that the model has started to repeat itself. */
#ifndef LOOP_H
#define LOOP_H
#include <stdbool.h>
#include <stddef.h>

/* Looks at the end of s. Returns how much to keep, up to the end of the first
 * copy of what repeats, or 0 when nothing does. Answers may repeat for good
 * reasons (tables, code), so they need far more evidence than reasoning. */
size_t loop_cut(const char *s, size_t n, bool answer);
#endif
