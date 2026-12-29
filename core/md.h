/* Just enough Markdown structure for chat replies, one block at a time. */
#ifndef MD_H
#define MD_H
#include "util.h"
typedef enum { MD_TEXT, MD_HEADING, MD_BULLET, MD_CODE, MD_TABLE } md_type;
typedef struct { md_type type; const char *start; size_t len; } md_block;
bool md_next(const char **p, md_block *b);     /* false at the end */
#endif
