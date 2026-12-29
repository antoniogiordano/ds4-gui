/* A client for MCP servers that speak over stdin and stdout. One call at a time. */
#ifndef MCP_H
#define MCP_H
#include <stdatomic.h>
#include "util.h"

typedef struct mcp mcp;
/* log: a file for what the server prints on stderr. */
mcp *mcp_open(const char *cwd, char *const argv[], char *const env[], const char *log, int timeout_ms, atomic_bool *stop, char err[ERR_MAX]);
/* args is a JSON object, and so is meta, extra data for the server, or NULL. False with err set when the call or the tool failed;
 * text has the tool's own words, if any; picture, if not NULL, its first picture. */
bool mcp_call(mcp *m, const char *tool, const char *args, const char *meta, int timeout_ms, atomic_bool *stop, buf *text, buf *picture, char err[ERR_MAX]);
/* Calls each with every tool of the server: name, description, inputSchema. */
bool mcp_tools(mcp *m, int timeout_ms, atomic_bool *stop, void (*each)(void *ctx, const json *tool), void *ctx, char err[ERR_MAX]);
bool mcp_alive(const mcp *m);                  /* false after a call got no answer: only good to close */
void mcp_close(mcp *m);                        /* accepts NULL */
#endif
