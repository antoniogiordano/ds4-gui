/* The chats on disk, one file each. A file only grows, one JSON object per
 * line, so a crash loses at most the line being written:
 *   {"chat":1,"folder":…,"title":…,"mode":…}   first line
 *   {"m":…} a message to the model    {"cut":n} only the first n remain
 *   {"id":n,…} what is on screen      {"stat":[…]} token counts */
#ifndef CHATS_H
#define CHATS_H
#include "tools.h"
#include "util.h"

typedef struct { char *file, *folder, *title; char *harness; double when; } chat_info; /* when: last change, seconds since 1970 */
/* Folder by folder, the most recent first, and so the chats in each. */
size_t chats_list(const char *dir, chat_info **out);
void chats_free(chat_info *c, size_t n);
/* Creates the file, and dir if needed. Returns its descriptor, or -1 with err set. */
int chat_create(const char *dir, const char *folder, const char *title, const char *harness, char **file, char err[ERR_MAX]);
/* Opens it for appending, without a last line cut by a crash. */
int chat_append_to(const char *file, char err[ERR_MAX]);
bool chat_write(int fd, buf *line);            /* adds the newline and empties line */
/* The whole file, or NULL with err set, and what its first line says. */
char *chat_read(const char *file, chat_info *info, char err[ERR_MAX]);
#endif
