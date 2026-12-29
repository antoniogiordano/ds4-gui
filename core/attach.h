/* Files dropped into the chat. */
#ifndef ATTACH_H
#define ATTACH_H
#include "util.h"

#define ATTACH_MAX 8
#define ATTACH_TEXT_MAX 40000
/* Reading time grows much faster than the area. On a 32 GB M5, square images:
 * 512 px 9 s, 768 px 28 s, 960 px 69 s. At 768 the model still reads 13 px
 * text from a 1280 px screenshot. */
#define ATTACH_IMAGE_SIDE 768

typedef enum { ATTACH_TEXT, ATTACH_IMAGE } attach_kind;
typedef struct { attach_kind kind; char *name; char *data; size_t len; } attachment; /* image data is JPEG */

/* data NULL reads the file at path; otherwise path only gives the name. */
bool attach_load(const char *path, const void *data, size_t len, bool vision, attachment *out, char err[ERR_MAX]);
/* One picture with left and right next to each other, at the same height. */
bool attach_beside(const attachment *left, const attachment *right, attachment *out);
void attach_free(attachment *a);
#endif
