/* A client for MCP servers that speak over stdin and stdout. One call at a time. */
#ifndef MCP_H
#define MCP_H
#include <stdatomic.h>
#include "util.h"

typedef struct mcp mcp;
/* log: a file for what the server prints on stderr. */
mcp *mcp_open(const char *cwd, char *const argv[], char *const env[], const char *log, int timeout_ms, atomic_bool *stop, char err[ERR_MAX]);
/* args is a JSON object. False with err set when the call or the tool failed;
 * text has the tool's own words, if any. */
bool mcp_call(mcp *m, const char *tool, const char *args, int timeout_ms, atomic_bool *stop, buf *text, char err[ERR_MAX]);
void mcp_close(mcp *m);                        /* accepts NULL */
#endif
