#include "mcp.h"
#include "system.h"
#include "tools.h"
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define LINE_MAX_BYTES (64u << 20)

struct mcp { pid_t pid; int in, out, id; buf got; bool lost; };

static bool put(mcp *m, const buf *b, long long deadline, atomic_bool *stop) {
    for (size_t at = 0; at < b->len;) {
        ssize_t n = write(m->in, b->p + at, b->len - at);
        if (n > 0) { at += (size_t)n; continue; }
        if (n < 0 && errno != EAGAIN && errno != EINTR) return false;
        if (now_ms() > deadline || (stop && atomic_load(stop))) return false;
        poll(&(struct pollfd){.fd = m->in, .events = POLLOUT}, 1, 50);
    }
    return true;
}
/* The next whole line, or NULL with err set. */
static char *line(mcp *m, long long deadline, atomic_bool *stop, char *err) {
    for (;;) {
        char *end = m->got.len ? memchr(m->got.p, '\n', m->got.len) : NULL;
        if (end) {
            size_t n = (size_t)(end - m->got.p);
            char *s = utf8_clean(m->got.p, n);
            memmove(m->got.p, end + 1, m->got.len - n);  /* with the final NUL */
            m->got.len -= n + 1;
            return s;
        }
        if (stop && atomic_load(stop)) { snprintf(err, ERR_MAX, "stopped by the user"); return NULL; }
        if (now_ms() > deadline) { snprintf(err, ERR_MAX, "timed out"); return NULL; }
        poll(&(struct pollfd){.fd = m->out, .events = POLLIN}, 1, 50);
        char data[65536];
        ssize_t n = read(m->out, data, sizeof data);
        if (n > 0) buf_add(&m->got, data, (size_t)n);
        if (!n || (n < 0 && errno != EAGAIN && errno != EINTR) || m->got.len > LINE_MAX_BYTES) {
            snprintf(err, ERR_MAX, "the MCP server closed the connection");
            return NULL;
        }
    }
}
/* Returns the whole answer; the caller frees it. */
static json *ask(mcp *m, const char *method, const char *params, int timeout_ms, atomic_bool *stop, char *err) {
    long long deadline = now_ms() + timeout_ms;
    int id = ++m->id;
    buf b = {0};
    buf_printf(&b, "{\"jsonrpc\":\"2.0\",\"id\":%d,\"method\":\"%s\",\"params\":%s}\n", id, method, params);
    bool sent = put(m, &b, deadline, stop);
    buf_free(&b);
    m->lost = true;                            /* until it answers */
    if (!sent) { snprintf(err, ERR_MAX, "the MCP server does not answer"); return NULL; }
    for (char *s; (s = line(m, deadline, stop, err));) {
        json *j = json_parse(s);
        free(s);
        const json *from = json_get(j, "id");
        if (json_str(json_get(j, "method"))) { /* a notice, or a request: we offer nothing */
            if (from && from->type == JSON_NUM) {
                buf_printf(&b, "{\"jsonrpc\":\"2.0\",\"id\":%.0f,\"error\":{\"code\":-32601,\"message\":\"not supported\"}}\n", from->num);
                put(m, &b, deadline, stop);
                buf_free(&b);
            }
        } else if ((int)json_num(from, 0) == id) {
            m->lost = false;
            const json *e = json_get(j, "error");
            if (!e) return j;
            const char *why = json_str(json_get(e, "message"));
            snprintf(err, ERR_MAX, "%s", why ? why : "the MCP server refused the call");
            json_free(j);
            return NULL;
        }
        json_free(j);
    }
    return NULL;
}

mcp *mcp_open(const char *cwd, char *const argv[], char *const env[], const char *log, int timeout_ms, atomic_bool *stop, char err[ERR_MAX]) {
    int in[2], out[2];
    if (pipe(in)) { snprintf(err, ERR_MAX, "%s", strerror(errno)); return NULL; }
    if (pipe(out)) { snprintf(err, ERR_MAX, "%s", strerror(errno)); close(in[0]); close(in[1]); return NULL; }
    pid_t pid = tool_spawn(cwd, argv, env, in[0], out[1], log, err);
    close(in[0]);
    close(out[1]);
    if (!pid) { close(in[1]); close(out[0]); return NULL; }
    fcntl(in[1], F_SETFL, O_NONBLOCK);
    sys_no_sigpipe(in[1]);
    fcntl(out[0], F_SETFL, O_NONBLOCK);
    fcntl(in[1], F_SETFD, FD_CLOEXEC);
    fcntl(out[0], F_SETFD, FD_CLOEXEC);
    mcp *m = xcalloc(1, sizeof *m);
    *m = (mcp){.pid = pid, .in = in[1], .out = out[0]};
    json *hello = ask(m, "initialize", "{\"protocolVersion\":\"2025-06-18\",\"capabilities\":{},\"clientInfo\":{\"name\":\"ds4-gui\",\"version\":\"1\"}}", timeout_ms, stop, err);
    buf b = {0};
    buf_puts(&b, "{\"jsonrpc\":\"2.0\",\"method\":\"notifications/initialized\"}\n");
    if (!hello || !put(m, &b, now_ms() + 1000, stop)) { mcp_close(m); m = NULL; }
    buf_free(&b);
    json_free(hello);
    return m;
}
bool mcp_call(mcp *m, const char *tool, const char *args, const char *meta, int timeout_ms, atomic_bool *stop, buf *text, buf *picture, char err[ERR_MAX]) {
    buf p = {0};
    buf_puts(&p, "{\"name\":");
    buf_json(&p, tool);
    buf_printf(&p, ",\"arguments\":%s", args);
    if (meta) buf_printf(&p, ",\"_meta\":%s", meta);
    buf_puts(&p, "}");
    json *j = ask(m, "tools/call", p.p, timeout_ms, stop, err);
    buf_free(&p);
    if (!j) return false;
    const json *r = json_get(j, "result");
    for (const json *c = json_first(json_get(r, "content")); c; c = c->next) {
        const char *s = json_str(json_get(c, "text"));
        if (s) buf_printf(text, "%s%s", text->len ? "\n" : "", s);
        const char *type = json_str(json_get(c, "type")), *data = json_str(json_get(c, "data"));
        if (picture && !picture->len && type && data && !strcmp(type, "image") && !buf_unbase64(picture, data)) buf_free(picture);
    }
    const json *bad = json_get(r, "isError");
    bool ok = r && !(bad && bad->num);
    if (!ok) snprintf(err, ERR_MAX, "the tool failed");
    json_free(j);
    return ok;
}
bool mcp_tools(mcp *m, int timeout_ms, atomic_bool *stop, void (*each)(void *ctx, const json *tool), void *ctx, char err[ERR_MAX]) {
    buf p = {0};
    buf_puts(&p, "{}");
    for (int page = 0; page < 50; page++) {
        json *j = ask(m, "tools/list", p.p, timeout_ms, stop, err);
        buf_free(&p);
        if (!j) return false;
        const json *r = json_get(j, "result");
        for (const json *t = json_first(json_get(r, "tools")); t; t = t->next) each(ctx, t);
        const char *next = json_str(json_get(r, "nextCursor"));
        if (next && *next) { buf_puts(&p, "{\"cursor\":"); buf_json(&p, next); buf_puts(&p, "}"); }
        json_free(j);
        if (!p.len) return true;
    }
    buf_free(&p);
    return true;
}
bool mcp_alive(const mcp *m) { return !m->lost; }
void mcp_close(mcp *m) {
    if (!m) return;
    close(m->in);
    siginfo_t gone = {0};                      /* a moment to clean up, then all it started is killed */
    for (int i = 0; i < 40 && !waitid(P_PID, (id_t)m->pid, &gone, WEXITED | WNOHANG | WNOWAIT) && !gone.si_pid; i++) usleep(25000);
    close(m->out);
    tool_kill(m->pid);
    buf_free(&m->got);
    free(m);
}
