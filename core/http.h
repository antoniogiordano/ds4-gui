/* Minimal HTTP client for ds4-server on this computer. */
#ifndef HTTP_H
#define HTTP_H
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include "util.h"

enum { HTTP_ERROR = -1, HTTP_STOPPED = -2 };
/* Return false to hang up: the request then ends with HTTP_STOPPED. */
typedef bool (*http_sink)(void *ctx, int status, const char *data, size_t n);
/* Returns the status once the reply has ended. idle_ms 0 waits forever, since
 * reading a long prompt or an image takes minutes. stop may be NULL. */
int http_request(int port, const char *method, const char *path, const char *body, int idle_ms,
                 atomic_bool *stop, http_sink sink, void *ctx, char err[ERR_MAX]);
#endif
