/* Just enough Markdown structure for chat replies, one block at a time. */
#ifndef MD_H
#define MD_H
#include "util.h"
typedef enum { MD_TEXT, MD_HEADING, MD_BULLET, MD_CODE, MD_TABLE } md_type;
typedef struct { md_type type; const char *start; size_t len; } md_block;
bool md_next(const char **p, md_block *b);     /* false at the end */
/* The inside of a block, with <b>, <i>, <tt> and <a href> around what is bold, italic,
 * code and a web link, the rest escaped: always well formed. The caller frees it. */
char *md_markup(const char *s, size_t n);
#endif
