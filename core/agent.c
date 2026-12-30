#include "agent.h"
#include "chats.h"
#include "http.h"
#include "loop.h"
#include "tools.h"
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#define MAX_NUDGES 2                           /* then answer without reasoning */
#define SAME_CALL_MAX 10
#define BAD_CALL_MAX 4                         /* in a row */
#define MAX_CALLS 32

typedef struct {
    int id;                                    /* transcript card */
    buf call_id, name, args;
    bool escape;                               /* draft ended in a backslash */
} call;

typedef struct {
    agent *a;
    int reply;                                 /* transcript id, 0 before any text */
    buf line, body, content, reasoning;
    call calls[MAX_CALLS];
    size_t ncalls;
    char finish[32], err[ERR_MAX];
    int tokens, prompt_tokens;
    bool quiet;                                /* a summary: nothing on screen */
    bool too_long, no_think, unseen;           /* unseen: the server could not read a picture */
    enum { NO_LOOP, LOOP_THINK, LOOP_ANSWER } loop;
    int nudges;
    size_t watch;                              /* reasoning before this was checked */
    const char *opening;                       /* sent to the model, not shown yet; or NULL */
} turn;

struct agent {
    char *root;
    int port;
    harness *h;                                /* used by the worker while busy */
    agent_options next, now;                   /* next: set by the interface, taken by agent_send; owns opening */
    attachment given;                          /* the last picture from the user */
    buf last_call;                             /* worker: to notice the same call again */
    int same_calls;
    size_t unread;                             /* worker: bytes of history the model has not counted yet */
    int history_tokens;
    char *dir, *file;                          /* where chats go; this one, once saved */
    int fd;                                    /* open while this chat is being saved, or -1 */
    agent_event_fn fn;
    void *ctx;
    char **messages;                           /* serialized; used by the worker while busy */
    size_t nmessages;
    pthread_t worker;
    bool joinable;
    atomic_bool stop, auto_edit;
    pthread_mutex_t lock;                      /* guards the fields below */
    pthread_cond_t cond;
    bool busy;
    int next_id, tokens, wait_id, answer;      /* answer: -1 none, 0 no, 1 yes */
    unsigned picked;                           /* with the answer to a question */
    char *other;
};

/* A chat that cannot be saved goes on: the work matters more. */
static void save(agent *a, buf *line) {
    if (a->fd < 0) { buf_free(line); return; }
    if (chat_write(a->fd, line)) return;
    char text[ERR_MAX];
    snprintf(text, sizeof text, "This chat is no longer being saved: %s", strerror(errno));
    close(a->fd);
    a->fd = -1;
    pthread_mutex_lock(&a->lock);
    int id = a->next_id++;
    pthread_mutex_unlock(&a->lock);
    a->fn(a->ctx, &(agent_event){.type = EV_ITEM, .id = id, .kind = ITEM_ERROR, .text = text});
}
static void push(agent *a, char *json_text) {
    buf b = {0};
    if (a->fd >= 0) { buf_puts(&b, "{\"m\":"); buf_puts(&b, json_text); buf_puts(&b, "}"); save(a, &b); }
    a->messages = xrealloc(a->messages, (a->nmessages + 1) * sizeof *a->messages);
    a->messages[a->nmessages++] = json_text;
}
static void truncate_to(agent *a, size_t n) {
    buf b = {0};
    if (a->fd >= 0 && a->nmessages > n) { buf_printf(&b, "{\"cut\":%zu}", n); save(a, &b); }
    while (a->nmessages > n) free(a->messages[--a->nmessages]);
}

static int new_id(agent *a) {
    pthread_mutex_lock(&a->lock);
    int id = a->next_id++;
    pthread_mutex_unlock(&a->lock);
    return id;
}
static int say(agent *a, item_kind kind, const char *text) {
    int id = new_id(a);
    a->fn(a->ctx, &(agent_event){.type = EV_ITEM, .id = id, .kind = kind, .text = text});
    if (kind == ITEM_NOTE || kind == ITEM_ERROR) {
        buf b = {0};
        buf_printf(&b, "{\"id\":%d,\"%s\":", id, kind == ITEM_NOTE ? "note" : "error");
        buf_json(&b, text);
        buf_puts(&b, "}");
        save(a, &b);
    }
    return id;
}
static void append(agent *a, int id, append_field field, const char *text) {
    if (*text) a->fn(a->ctx, &(agent_event){.type = EV_APPEND, .id = id, .field = field, .text = text});
}
static void tell_status(agent *a, bool busy, int tokens) {
    pthread_mutex_lock(&a->lock);
    a->busy = busy;
    if (tokens) a->tokens = tokens;
    tokens = a->tokens;
    pthread_mutex_unlock(&a->lock);
    buf b = {0};
    buf_printf(&b, "{\"stat\":[%d,%d,%zu]}", tokens, a->history_tokens, a->unread);
    save(a, &b);
    a->fn(a->ctx, &(agent_event){.type = EV_STATUS, .busy = busy, .tokens = tokens});
}
/* The options of a question. The card always has a place for another answer, so
 * one that only says "other" is left out: models add it even when told not to. */
static size_t options_of(const json *args, const char *out[ASK_MAX]) {
    static const char *const other[] = {"other", "altro", "altra", "something else", "qualcos'altro", "otro", "autre", "andere"};
    size_t n = 0;
    for (const json *o = json_first(json_get(args, "options")); o && n < ASK_MAX; o = o->next) {
        const char *s = json_str(o);
        if (!s) continue;
        size_t len = strlen(s);
        while (len && strchr(" .:", s[len - 1])) len--;
        if (len >= 3 && !memcmp(s + len - 3, "\xe2\x80\xa6", 3)) len -= 3;
        bool skip = false;
        for (size_t i = 0; i < sizeof other / sizeof *other; i++) if (len == strlen(other[i]) && !strncasecmp(s, other[i], len)) skip = true;
        if (!skip) out[n++] = s;
    }
    return n;
}
static void show_tool(agent *a, const call *c, const json *args, tool_status s, const char *output, const attachment *image) {
    const char *name = buf_str(&c->name), *path = json_str(json_get(args, "path")), *cmd = json_str(json_get(args, json_get(args, "code") ? "code" : "command"));
    bool edit = !strcmp(name, "edit");
    char *title = xstrdup(cmd ? cmd : path ? path : "");
    title[strcspn(title, "\n")] = 0;
    const harness_tool *t = harness_find(a->h, name);
    buf own = {0};                             /* not a native tool: show all that will run */
    if (args && t && t->kind != TOOL_NATIVE) {
        buf_printf(&own, t->kind == TOOL_COMMAND ? "%s" : "MCP server: %s", t->command);
        for (const json *v = args->type == JSON_OBJ ? args->child : NULL; v; v = v->next) {
            buf_printf(&own, "\n%s = ", v->key);
            if (json_str(v)) buf_puts(&own, v->str); else json_write(&own, v);
        }
    }
    const char *options[ASK_MAX];
    size_t noptions = 0;
    if (!strcmp(name, "ask")) {
        const char *q = json_str(json_get(args, "question"));
        free(title);
        title = xstrdup(q ? q : "");
        noptions = options_of(args, options);
    }
    a->fn(a->ctx, &(agent_event){
        .type = EV_ITEM, .id = c->id, .kind = ITEM_TOOL, .status = s, .name = name, .title = title, .output = output, .files = image, .file_count = image && image->data,
        .detail = own.len ? own.p : cmd ? cmd : !strcmp(name, "write") ? json_str(json_get(args, "content")) : NULL,
        .old_text = edit ? json_str(json_get(args, "old")) : NULL, .new_text = edit ? json_str(json_get(args, "new")) : NULL,
        .options = options, .option_count = noptions, .multiple = json_get(args, "multiple") && json_get(args, "multiple")->num != 0});
    free(title);
    buf_free(&own);
    if (s != TOOL_OK && s != TOOL_FAILED && s != TOOL_DENIED) return;
    buf b = {0};
    buf_printf(&b, "{\"id\":%d,\"tool\":", c->id);
    buf_json(&b, name);
    buf_printf(&b, ",\"status\":\"%s\",\"args\":", s == TOOL_OK ? "ok" : s == TOOL_DENIED ? "denied" : "failed");
    buf_json(&b, buf_str(&c->args));
    if (output) { buf_puts(&b, ",\"output\":"); buf_json(&b, output); }
    if (image && image->data) { buf_puts(&b, ",\"image\":\""); buf_base64(&b, image->data, image->len); buf_puts(&b, "\""); }
    buf_puts(&b, "}");
    save(a, &b);
}

/* ---- One reply from the model ---- */

/* Arguments arrive as growing JSON: undo the escapes to make it readable. */
static void draft(agent *a, call *c, const char *s) {
    buf b = {0};
    for (; *s; s++) {
        if (c->escape) {
            c->escape = false;
            if (*s == 'n') buf_add(&b, "\n", 1);
            else if (*s == 't') buf_add(&b, "\t", 1);
            else if (*s == '"' || *s == '\\' || *s == '/') buf_add(&b, s, 1);
            else { buf_add(&b, "\\", 1); buf_add(&b, s, 1); }
        } else if (*s == '\\') c->escape = true;
        else buf_add(&b, s, 1);
    }
    append(a, c->id, FIELD_DRAFT, buf_str(&b));
    buf_free(&b);
}

/* The server returns only what follows the opening. Show it, and keep it in the
 * history, once the model has really started from it. */
static void show_opening(turn *t) {
    if (!t->opening) return;
    bool think = t->a->now.think != THINK_OFF;
    if (!t->reply) t->reply = say(t->a, ITEM_ASSISTANT, "");
    buf_puts(think ? &t->reasoning : &t->content, t->opening);
    append(t->a, t->reply, think ? FIELD_REASONING : FIELD_TEXT, t->opening);
    t->opening = NULL;
}

static void on_event(turn *t, const char *text) {
    json *root = json_parse(text);
    const json *e = json_get(root, "error"), *u = json_get(root, "usage"), *ch = json_first(json_get(root, "choices"));
    const json *d = json_get(ch, "delta");
    const char *s;
    if (!root) snprintf(t->err, ERR_MAX, "invalid reply from ds4-server");
    if (e && e->type != JSON_NULL) snprintf(t->err, ERR_MAX, "%s", (s = json_str(json_get(e, "message"))) ? s : "ds4-server error");
    if (u && u->type == JSON_OBJ) {
        t->prompt_tokens = (int)json_num(json_get(u, "prompt_tokens"), 0);
        t->tokens = t->prompt_tokens + (int)json_num(json_get(u, "completion_tokens"), 0);
    }
    if ((s = json_str(json_get(ch, "finish_reason")))) snprintf(t->finish, sizeof t->finish, "%s", s);

    const char *think = json_str(json_get(d, "reasoning_content")), *say_text = json_str(json_get(d, "content"));
    if (t->quiet) {
        if (think) buf_puts(&t->reasoning, think);
        if (say_text) buf_puts(&t->content, say_text);
        json_free(root);
        return;
    }
    if ((think && *think) || (say_text && *say_text) || json_first(json_get(d, "tool_calls"))) show_opening(t);
    if (((think && *think) || (say_text && *say_text)) && !t->reply) t->reply = say(t->a, ITEM_ASSISTANT, "");
    if (think) { buf_puts(&t->reasoning, think); append(t->a, t->reply, FIELD_REASONING, think); }
    if (say_text) { buf_puts(&t->content, say_text); append(t->a, t->reply, FIELD_TEXT, say_text); }

    for (const json *c = json_first(json_get(d, "tool_calls")); c; c = c->next) {
        int i = (int)json_num(json_get(c, "index"), 0);
        if (i < 0 || i >= MAX_CALLS || (size_t)i > t->ncalls) { snprintf(t->err, ERR_MAX, "too many tool calls in one reply"); break; }
        call *k = &t->calls[i];
        const json *f = json_get(c, "function");
        const char *id = json_str(json_get(c, "id")), *name = json_str(json_get(f, "name")), *args = json_str(json_get(f, "arguments"));
        bool fresh = (size_t)i == t->ncalls;
        if (fresh) { t->ncalls++; k->id = new_id(t->a); }
        if (id && *id) { buf_free(&k->call_id); buf_puts(&k->call_id, id); }
        if (name && *name) { buf_free(&k->name); buf_puts(&k->name, name); }
        if (fresh || (name && *name)) show_tool(t->a, k, NULL, TOOL_DRAFTING, NULL, NULL);
        if (args) { buf_puts(&k->args, args); draft(t->a, k, args); }
    }
    json_free(root);
}

/* Cut a repeating reply back to its first copy. */
static bool looping(turn *t) {
    if (t->ncalls) return false;
    bool answer = t->content.len > 0;
    buf *b = answer ? &t->content : &t->reasoning;
    size_t from = answer ? 0 : t->watch, keep = b->len > from ? loop_cut(b->p + from, b->len - from, answer) : 0;
    if (!keep) return false;
    b->len = from + keep;
    b->p[b->len] = 0;
    t->loop = answer ? LOOP_ANSWER : LOOP_THINK;
    return true;
}

static bool on_data(void *ctx, int status, const char *data, size_t n) {
    turn *t = ctx;
    if (status != 200) { if (t->body.len < 65536) buf_add(&t->body, data, n); return true; }
    while (n) {
        const char *nl = memchr(data, '\n', n);
        size_t part = nl ? (size_t)(nl - data) : n;
        buf_add(&t->line, data, part);
        if (!nl) return true;
        data = nl + 1;
        n -= part + 1;
        const char *p = t->line.p;
        if (!strncmp(p, "data:", 5)) {
            p += 5 + strspn(p + 5, " ");
            t->line.p[t->line.len - (t->line.p[t->line.len - 1] == '\r')] = 0;
            if (*p && strcmp(p, "[DONE]") && !*t->err) {
                on_event(t, p);
                if (looping(t)) return false;
            }
        }
        t->line.len = 0;
        t->line.p[0] = 0;
    }
    return true;
}

/* Returns 200, HTTP_STOPPED, or HTTP_ERROR with t->err set. A loop counts as 200, with t->loop set. */
static int ask_once(agent *a, turn *t) {
    buf b = {0};
    buf_puts(&b, "{\"model\":\"deepseek-v4-flash\",\"messages\":["); /* an alias: the server uses its loaded model */
    for (size_t i = 0; i < a->nmessages; i++) { if (i) buf_puts(&b, ","); buf_puts(&b, a->messages[i]); }
    buf_puts(&b, "],");
    const char *inject = t->opening ? t->opening : t->nudges && !t->no_think ? t->reasoning.p : NULL;
    if (a->now.think == THINK_OFF || t->no_think) buf_puts(&b, "\"think\":false,");
    else buf_printf(&b, "\"reasoning_effort\":\"%s\",", a->now.think == THINK_LOW ? "low" : "high");
    if (inject) { buf_puts(&b, "\"inject\":"); buf_json(&b, inject); buf_puts(&b, ","); }
    buf_puts(&b, "\"tools\":");
    harness_tools_json(a->h, &b);
    buf_puts(&b, ",\"temperature\":0.3,\"stream\":true,\"stream_options\":{\"include_usage\":true}}");
    char err[ERR_MAX] = "";
    int r = http_request(a->port, "POST", "/v1/chat/completions", b.p, 0, &a->stop, on_data, t, err);
    buf_free(&b);
    if (r == HTTP_STOPPED) return t->loop && !atomic_load(&a->stop) ? 200 : r;
    if (r == HTTP_ERROR) snprintf(t->err, ERR_MAX, "%s", err);
    else if (r != 200) {
        json *j = json_parse(buf_str(&t->body));
        const char *code = json_str(json_get(json_get(j, "error"), "code"));
        t->too_long = code && !strcmp(code, "context_length_exceeded");
        const char *m = json_str(json_get(json_get(j, "error"), "message"));
        t->unseen = !t->too_long && m && (strstr(m, "vision") || strstr(m, "image"));
        snprintf(t->err, ERR_MAX, "ds4-server %d: %.300s", r, m ? m : buf_str(&t->body));
        json_free(j);
    } else if (!*t->err && !*t->finish) /* the reply ends with the connection, so a cut one looks complete */
        snprintf(t->err, ERR_MAX, "ds4-server cut the reply short");
    return *t->err ? HTTP_ERROR : 200;
}

/* A picture that the server cannot read would make every later request fail, as
 * all of them carry it. Which one is not said: leave out those of the newest
 * message that has any. False when there are none. */
#define IMAGE_START "{\"type\":\"image_url\",\"image_url\":{\"url\":\"data:image/jpeg;base64,"
#define IMAGE_END "\"}},"
static bool leave_out(agent *a) {
    size_t i = a->nmessages, n = a->nmessages;
    while (i && !strstr(a->messages[i - 1], IMAGE_START)) i--;  /* text has its quotes escaped: never a match */
    if (!i--) return false;
    char **tail = xcalloc(n - i, sizeof *tail);
    for (size_t k = i; k < n; k++) tail[k - i] = xstrdup(a->messages[k]);
    buf b = {0};
    const char *s = tail[0];
    for (const char *at, *end; (at = strstr(s, IMAGE_START)) && (end = strstr(at, IMAGE_END)); s = end + strlen(IMAGE_END)) {
        buf_add(&b, s, (size_t)(at - s));
        buf_puts(&b, "{\"type\":\"text\",\"text\":\"[A picture was here, but the server could not read it, so you have not seen it. "
                     "Go by the rest, and say so if it matters. Another picture may work.]\"},");
    }
    buf_puts(&b, s);
    free(tail[0]);
    tail[0] = buf_take(&b);
    truncate_to(a, i);
    for (size_t k = i; k < n; k++) push(a, tail[k - i]);
    free(tail);
    return true;
}

/* When the reasoning goes round in circles, take it back to the first copy, let
 * the model notice in its own voice, and go on from there. If that fails, get
 * the answer without reasoning. */
static int ask(agent *a, turn *t) {
    for (;;) {
        int r = ask_once(a, t);
        if (r == HTTP_ERROR && t->unseen && !atomic_load(&a->stop) && leave_out(a)) {
            char note[ERR_MAX + 80];
            snprintf(note, sizeof note, "A picture could not be read, so the model goes on without it. (%s)", t->err);
            say(a, ITEM_NOTE, note);
            t->unseen = false;
            *t->err = 0;
            buf_free(&t->body);
            continue;
        }
        if (r != 200 || t->loop != LOOP_THINK || t->quiet) return r;
        t->loop = NO_LOOP;
        t->line.len = 0;
        *t->finish = 0;
        if (t->nudges < MAX_NUDGES && a->now.can_inject) {
            t->nudges++;
            while (t->reasoning.len && strchr(" \t\r\n", t->reasoning.p[t->reasoning.len - 1])) t->reasoning.p[--t->reasoning.len] = 0;
            const char *nudge = "\n\nI'm looping, I stop it here. Let me act on what I already know.";
            buf_puts(&t->reasoning, nudge);
            append(a, t->reply, FIELD_REASONING, nudge);
            t->watch = t->reasoning.len;
        } else {
            t->no_think = true;
            buf_free(&t->reasoning);
            t->watch = 0;
            say(a, ITEM_NOTE, "The reasoning kept repeating: the model goes on without it.");
        }
    }
}

static void remember(agent *a, const turn *t, bool with_calls) {
    if (!t->content.len && !(with_calls && t->ncalls)) return;
    buf b = {0};
    buf_puts(&b, "{\"role\":\"assistant\",\"content\":");
    buf_json(&b, buf_str(&t->content));
    if (t->reasoning.len) { buf_puts(&b, ",\"reasoning_content\":"); buf_json(&b, t->reasoning.p); }
    if (with_calls && t->ncalls) {
        buf_puts(&b, ",\"tool_calls\":[");
        for (size_t i = 0; i < t->ncalls; i++) {
            buf_puts(&b, i ? ",{\"id\":" : "{\"id\":");
            buf_json(&b, buf_str(&t->calls[i].call_id));
            buf_puts(&b, ",\"type\":\"function\",\"function\":{\"name\":");
            buf_json(&b, buf_str(&t->calls[i].name));
            buf_puts(&b, ",\"arguments\":");
            buf_json(&b, buf_str(&t->calls[i].args));
            buf_puts(&b, "}}");
        }
        buf_puts(&b, "]");
    }
    buf_puts(&b, "}");
    push(a, buf_take(&b));
}

/* What the user saw of this reply. */
static void save_reply(agent *a, const turn *t) {
    if (!t->reply || a->fd < 0) return;
    buf b = {0};
    buf_printf(&b, "{\"id\":%d,\"think\":", t->reply);
    buf_json(&b, buf_str(&t->reasoning));
    buf_puts(&b, ",\"text\":");
    buf_json(&b, buf_str(&t->content));
    buf_puts(&b, "}");
    save(a, &b);
}

static bool approved(agent *a, const call *c, const json *args) {
    pthread_mutex_lock(&a->lock);
    a->wait_id = c->id;                        /* before showing it: the answer may be instant */
    a->answer = -1;
    a->picked = 0;
    free(a->other);
    a->other = NULL;
    pthread_mutex_unlock(&a->lock);
    show_tool(a, c, args, TOOL_WAITING, NULL, NULL);
    pthread_mutex_lock(&a->lock);
    while (a->answer < 0 && !atomic_load(&a->stop)) pthread_cond_wait(&a->cond, &a->lock);
    bool yes = a->answer == 1 && !atomic_load(&a->stop);
    a->wait_id = 0;
    pthread_mutex_unlock(&a->lock);
    return yes;
}

/* Questions wait like approvals do. Returns the text for the model. */
static char *question(agent *a, const call *c, const json *args, tool_status *s) {
    const char *q = json_str(json_get(args, "question"));
    size_t n = 0;
    bool plain = true;
    for (const json *o = json_first(json_get(args, "options")); o; o = o->next, n++) if (!json_str(o) || !o->str[strspn(o->str, " \t\r\n")]) plain = false;
    if (!q || !*q || !plain || n < 2 || n > ASK_MAX) return xstrdup("error: ask needs a question and options, a list of 2 to 8 short texts");
    bool answered = approved(a, c, args);
    if (atomic_load(&a->stop)) { *s = TOOL_DENIED; return xstrdup("stopped by the user"); }
    *s = TOOL_OK;
    pthread_mutex_lock(&a->lock);
    unsigned picked = answered ? a->picked : 0;
    char *other = answered ? a->other : NULL;
    if (other) a->other = NULL;
    pthread_mutex_unlock(&a->lock);
    buf b = {0};
    const char *options[ASK_MAX];
    size_t count = options_of(args, options);
    for (size_t i = 0; i < count; i++) if (picked >> i & 1) buf_printf(&b, "%s\"%s\"", b.len ? ", " : "The user chose: ", options[i]);
    if (other) buf_printf(&b, "%sThe user wrote: %s", b.len ? "\n" : "", other);
    if (!b.len) buf_puts(&b, "The user leaves the choice to you: decide, and say what you chose.");
    free(other);
    return buf_take(&b);
}

/* write and edit cannot leave the project. Files in .git can still run
 * commands later, through hooks and settings, so those are always asked. */
static bool must_ask(agent *a, const char *name, const json *args) {
    const harness_tool *t = harness_find(a->h, name);
    if (!t || !t->ask) return false;           /* unknown: refused, not asked */
    if (t->kind != TOOL_NATIVE) return true;
    if (!atomic_load(&a->auto_edit) || (strcmp(name, "write") && strcmp(name, "edit"))) return true;
    const char *p = json_str(json_get(args, "path"));
    while (p && *p) {
        size_t n = strcspn(p, "/");
        if (n == 4 && !strncasecmp(p, ".git", 4)) return true;
        p += n + (p[n] == '/');
    }
    return false;
}

static void add_image(buf *b, const attachment *f) {
    buf_puts(b, IMAGE_START);
    buf_base64(b, f->data, f->len);
    buf_puts(b, IMAGE_END);
}

/* Every call gets a result, even after Stop: the history must stay valid.
 * Only a user message can carry pictures, so they are collected for one that
 * follows all the results. */
static void run_call(agent *a, const call *c, buf *pictures) {
    json *args = json_parse(c->args.len ? c->args.p : "{}");
    const char *name = buf_str(&c->name);
    tool_status s = TOOL_FAILED;
    attachment image = {0};
    char *out;
    if (atomic_load(&a->stop)) out = xstrdup("error: stopped by the user");
    else if (!args || args->type != JSON_OBJ) out = xstrdup("error: arguments are not a JSON object");
    else if (!strcmp(name, "ask") && harness_find(a->h, "ask")) out = question(a, c, args, &s);
    else if (must_ask(a, name, args) && !approved(a, c, args)) {
        s = TOOL_DENIED;
        out = xstrdup(atomic_load(&a->stop) ? "stopped by the user" : "The user denied this action. Do not retry it: ask or try another way.");
    } else {
        bool ok;
        show_tool(a, c, args, TOOL_RUNNING, NULL, NULL);
        out = tool_run(a->h, a->root, name, args, &a->stop, &ok, &image, a->given.data ? &a->given : NULL);
        if (ok) s = TOOL_OK;
    }
    /* The same call with the same result teaches the model nothing. */
    buf sig = {0}, seen = {0};
    buf_printf(&sig, "%s\n%s\n%s", name, buf_str(&c->args), out);
    a->same_calls = a->last_call.len && !strcmp(a->last_call.p, sig.p) ? a->same_calls + 1 : 1;
    buf_free(&a->last_call);
    a->last_call = sig;
    buf_puts(&seen, out);
    if (a->same_calls >= 3) buf_printf(&seen, "\n[You made this exact call %d times in a row, always with this result. Do something different, or finish.]", a->same_calls);
    if (image.data && !a->now.vision) buf_puts(&seen, "\n[You cannot see pictures: this one was shown to the user. Go by the measures.]");
    else if (image.data && a->same_calls < 2) {
        buf_puts(&seen, "\n[The picture follows.]");
        add_image(pictures, &image);
        a->unread += 3000;
    } else if (image.data) buf_puts(&seen, "\n[Same picture as before.]");
    a->unread += seen.len;
    buf b = {0};
    buf_puts(&b, "{\"role\":\"tool\",\"tool_call_id\":");
    buf_json(&b, buf_str(&c->call_id));
    buf_puts(&b, ",\"content\":");
    buf_json(&b, buf_str(&seen));
    buf_free(&seen);
    buf_puts(&b, "}");
    push(a, buf_take(&b));
    show_tool(a, c, args, s, out, &image);
    if (image.data) attach_free(&image);
    json_free(args);
    free(out);
}

static void turn_free(turn *t) {
    buf_free(&t->line); buf_free(&t->body); buf_free(&t->content); buf_free(&t->reasoning);
    for (size_t i = 0; i < t->ncalls; i++) { buf_free(&t->calls[i].call_id); buf_free(&t->calls[i].name); buf_free(&t->calls[i].args); }
    free(t);
}

/* ---- Long work in a small context ---- */

static bool nearly_full(const agent *a) {      /* the summary itself needs room too */
    return a->now.context && a->history_tokens + (long)a->unread / 3 > a->now.context * 7L / 10;
}

/* Replace everything after the user's request with a summary by the model, so
 * the work can go on. lost: what the model was thinking when it ran out. */
static bool compact(agent *a, size_t *request, const char *lost) {
    say(a, ITEM_NOTE, "Context almost full: summarizing and going on.");
    size_t before = a->nmessages;
    int fd = a->fd;
    a->fd = -1;                                /* this request does not belong to the chat */
    push(a, xstrdup("{\"role\":\"user\",\"content\":\"The context is almost full and this conversation is about to be replaced by your summary. "
                    "Without calling tools, write what is needed to continue: goal, decisions, files changed and how, what was verified, "
                    "facts learned (paths, names, errors), and the exact next step.\"}"));
    turn *t = xcalloc(1, sizeof *t);
    t->a = a;
    t->quiet = true;
    int r = ask(a, t);
    truncate_to(a, before);
    a->fd = fd;
    if (r == HTTP_STOPPED) { turn_free(t); return false; }
    bool good = r == 200 && !t->loop && t->content.len && !strcmp(t->finish, "stop");
    buf text = {0}, b = {0};
    buf_printf(&text, "[The context was full. %s]\n%s\n\n", good ? "Your summary of the work so far:" : "The earlier work was dropped: inspect the project to see what is already done.",
               good ? t->content.p : "");
    if (lost && *lost) {
        size_t n = strlen(lost), from = n > 3000 ? n - 3000 : 0;
        char *tail = utf8_clean(lost + from, n - from);
        buf_printf(&text, "You were interrupted while writing this:\n%s\n\n", tail);
        free(tail);
    }
    buf_puts(&text, "Continue with the request above from the next step. Do not repeat finished work.");
    buf_puts(&b, "{\"role\":\"user\",\"content\":");
    buf_json(&b, text.p);
    buf_puts(&b, "}");
    char *ask_again = xstrdup(a->messages[*request]), *system = xstrdup(a->messages[0]);
    truncate_to(a, 0);
    push(a, system);
    push(a, ask_again);
    push(a, buf_take(&b));
    *request = 1;
    a->history_tokens = 0;
    a->unread = text.len + strlen(ask_again);
    if (a->unread > 60000) a->unread = 0;      /* mostly an image: the server will count it */
    buf_free(&text);
    turn_free(t);
    return true;
}

/* The loop: generate, run the requested tools, feed the results back. It has no
 * limit of its own: it ends when the model is done or the user stops it. */
static void *work(void *arg) {
    agent *a = arg;
    size_t mark = a->nmessages - 1;            /* the user's message */
    buf notes = {0};
    harness_connect(a->h, a->root, &a->stop, &notes);
    for (char *s = notes.p; s; ) {
        char *end = strchr(s, '\n');
        if (end) *end++ = 0;
        if (!atomic_load(&a->stop)) say(a, ITEM_NOTE, s);
        s = end;
    }
    buf_free(&notes);
    bool more = true, first = true;
    int overflows = 0, bad_calls = 0;          /* in a row */
    while (more) {
        if (nearly_full(a) && a->nmessages > 3 && !compact(a, &mark, NULL)) {
            say(a, ITEM_NOTE, "Stopped.");
            tell_status(a, false, 0);
            return NULL;
        }
        turn *t = xcalloc(1, sizeof *t);
        t->a = a;
        if (first && *a->now.opening) t->opening = a->now.opening;
        first = false;
        int r = ask(a, t);
        save_reply(a, t);
        bool full = t->too_long || (r == 200 && !strcmp(t->finish, "length"));
        if (full && ++overflows <= 2 && (!t->too_long || a->nmessages > mark + 1)) {
            for (size_t i = 0; i < t->ncalls; i++) show_tool(a, &t->calls[i], NULL, TOOL_FAILED, "interrupted: context full", NULL);
            more = compact(a, &mark, t->content.len ? t->content.p : t->reasoning.p);
            if (!more) { say(a, ITEM_NOTE, "Stopped."); tell_status(a, false, 0); }
            turn_free(t);
            continue;
        }
        /* ds4-server hides a tool call it cannot parse, so the reply looks finished. An
         * empty one says the same, from a server without our patch. */
        bool bad = r == 200 && !full && !t->loop && !t->ncalls && !atomic_load(&a->stop)
            && (!strcmp(t->finish, "invalid_tool_call") || (!strcmp(t->finish, "stop") && !t->content.len));
        bad_calls = bad ? bad_calls + 1 : 0;
        more = r == 200 && t->ncalls && !full;
        remember(a, t, more);
        if (r == 200) { a->history_tokens = t->tokens; a->unread = 0; }
        if (more) {
            overflows = 0;
            tell_status(a, true, t->tokens);
            buf pictures = {0}, b = {0};
            for (size_t i = 0; i < t->ncalls; i++) run_call(a, &t->calls[i], &pictures);
            if (pictures.len) {
                buf_printf(&b, "{\"role\":\"user\",\"content\":[%s{\"type\":\"text\",\"text\":\"(Picture from look, in order. Compare it with my request, then go on.)\"}]}", pictures.p);
                push(a, buf_take(&b));
            }
            buf_free(&pictures);
            more = !atomic_load(&a->stop);
            if (!more) r = HTTP_STOPPED;
        } else for (size_t i = 0; i < t->ncalls; i++) show_tool(a, &t->calls[i], NULL, TOOL_FAILED, "interrupted", NULL);
        if (bad && bad_calls < BAD_CALL_MAX) {
            say(a, ITEM_NOTE, "The model wrote a tool call that cannot be read: asking it to write it again.");
            push(a, xstrdup("{\"role\":\"user\",\"content\":\"[Automatic message: your last reply had no answer and no valid tool call, so nothing was run. "
                            "If you meant to call a tool, call it again with arguments that are valid JSON: every name and every text in double quotes, "
                            "line breaks written as \\\\n. If the work is finished, write the final answer.]\"}"));
            tell_status(a, true, t->tokens);
            turn_free(t);
            more = true;
            continue;
        }
        if (r == HTTP_STOPPED) say(a, ITEM_NOTE, "Stopped.");
        else if (r == HTTP_ERROR) {
            /* A message the model never answered, such as one too long for the
             * context, would make every later request fail as well. */
            if (a->nmessages == mark + 1) truncate_to(a, mark);
            say(a, ITEM_ERROR, t->err);
        } else if (bad) say(a, ITEM_NOTE, "Stopped: the model keeps writing tool calls that cannot be read. Send \"continue\" to try again.");
        else if (full) say(a, ITEM_NOTE, "Stopped: this request does not fit in the context, not even after summarizing it.");
        else if (t->loop) say(a, ITEM_NOTE, "Stopped: the reply kept repeating the same text.");
        else if (more && a->same_calls >= SAME_CALL_MAX) {
            say(a, ITEM_NOTE, "Stopped: the model kept repeating the same action, with the same result.");
            more = false;
        }
        if (!more) tell_status(a, false, t->tokens);
        turn_free(t);
    }
    return NULL;
}

/* ---- Calls from the interface ---- */

static void start_history(agent *a) {         /* of a chat not saved yet */
    buf text = {0}, b = {0};
    truncate_to(a, 0);
    const char *s = a->h->prompt;
    for (const char *at; (at = strstr(s, "{folder}")); s = at + 8) {
        buf_add(&text, s, (size_t)(at - s));
        buf_puts(&text, a->root);
    }
    buf_puts(&text, s);
    if (harness_find(a->h, "ask")) buf_puts(&text, " When the request leaves open something that changes the result and only the user can know, use ask before starting; decide the rest yourself.");
    buf_puts(&text, " Always answer in the language of the user's latest message.");
    buf_puts(&b, "{\"role\":\"system\",\"content\":");
    buf_json(&b, text.p);
    buf_puts(&b, "}");
    push(a, buf_take(&b));
    buf_free(&text);
}

agent *agent_new(const char *folder, int port, agent_event_fn fn, void *ctx, char err[ERR_MAX]) {
    char *root = realpath(folder, NULL);
    if (!root) { snprintf(err, ERR_MAX, "The folder does not exist: %s", folder); return NULL; }
    agent *a = xcalloc(1, sizeof *a);
    a->root = root;
    a->h = harness_load("code");
    a->port = port;
    a->fn = fn;
    a->ctx = ctx;
    a->next_id = 1;
    a->fd = -1;
    a->next = (agent_options){.think = THINK_HIGH, .opening = xstrdup("")};
    a->now.opening = xstrdup("");
    pthread_mutex_init(&a->lock, NULL);
    pthread_cond_init(&a->cond, NULL);
    start_history(a);
    return a;
}
void agent_save_in(agent *a, const char *dir) { free(a->dir); a->dir = xstrdup(dir); }
const char *agent_file(const agent *a) { return a->file; }

/* ---- Saved chats ---- */

static void title_of(const char *text, const attachment *files, size_t count, char out[128]) {
    text += strspn(text, " \t\r\n");
    if (!*text) text = count ? files[0].name : "";
    size_t n = strcspn(text, "\r\n"), at = 0;
    for (size_t seq, chars = 0; at < n && chars < 60 && (seq = utf8_seq(text + at, n - at)) && at + seq < 120; at += seq) chars++;
    snprintf(out, 128, "%.*s%s", (int)at, text, at < n ? "…" : "");
}
/* At the first message: a chat nobody wrote in leaves no file. */
static void start_saving(agent *a, const char *title) {
    char err[ERR_MAX] = "", text[ERR_MAX + 64];
    if (!a->dir || a->file) return;
    if ((a->fd = chat_create(a->dir, a->root, title, a->h->id, &a->file, err)) < 0) {
        snprintf(text, sizeof text, "This chat cannot be saved: %s", err);
        say(a, ITEM_ERROR, text);
        return;
    }
    size_t n = a->nmessages;
    char **old = a->messages;
    a->messages = NULL;
    a->nmessages = 0;
    for (size_t i = 0; i < n; i++) push(a, old[i]);
    free(old);
}
static void stop_saving(agent *a) {
    if (a->fd >= 0) close(a->fd);
    a->fd = -1;
    free(a->file);
    a->file = NULL;
}
static void picture(const char *name, const char *base64, attachment *out) {
    buf b = {0};
    if (!base64 || !buf_unbase64(&b, base64) || !b.len) { buf_free(&b); return; }
    size_t len = b.len;                        /* buf_take empties it */
    *out = (attachment){.kind = ATTACH_IMAGE, .name = xstrdup(name), .len = len, .data = buf_take(&b)};
}
static void replay(agent *a, const json *j) {
    int id = (int)json_num(json_get(j, "id"), 0);
    const char *s;
    if ((s = json_str(json_get(j, "tool")))) {
        const char *args = json_str(json_get(j, "args")), *st = json_str(json_get(j, "status"));
        call c = {.id = id};
        attachment image = {0};
        buf_puts(&c.name, s);
        buf_puts(&c.args, args ? args : "");
        picture("view", json_str(json_get(j, "image")), &image);
        json *parsed = json_parse(buf_str(&c.args));
        show_tool(a, &c, parsed, st && !strcmp(st, "ok") ? TOOL_OK : st && !strcmp(st, "denied") ? TOOL_DENIED : TOOL_FAILED, json_str(json_get(j, "output")), &image);
        json_free(parsed);
        if (image.data) attach_free(&image);
        buf_free(&c.name);
        buf_free(&c.args);
    } else if ((s = json_str(json_get(j, "user")))) {
        attachment files[ATTACH_MAX] = {0};
        size_t n = 0;
        for (const json *f = json_first(json_get(j, "files")); f && n < ATTACH_MAX; f = f->next, n++) {
            const char *name = json_str(json_get(f, "name"));
            picture(name ? name : "", json_str(json_get(f, "image")), &files[n]);
            if (!files[n].data) files[n] = (attachment){.kind = ATTACH_TEXT, .name = xstrdup(name ? name : "")};
        }
        a->fn(a->ctx, &(agent_event){.type = EV_ITEM, .id = id, .kind = ITEM_USER, .text = s, .files = files, .file_count = n});
        for (size_t i = 0; i < n; i++) {
            if (files[i].kind == ATTACH_IMAGE) { attach_free(&a->given); a->given = files[i]; }
            else attach_free(&files[i]);
        }
    } else if ((s = json_str(json_get(j, "text")))) {
        const char *think = json_str(json_get(j, "think"));
        a->fn(a->ctx, &(agent_event){.type = EV_ITEM, .id = id, .kind = ITEM_ASSISTANT, .text = ""});
        append(a, id, FIELD_REASONING, think ? think : "");
        append(a, id, FIELD_TEXT, s);
    } else if ((s = json_str(json_get(j, "note"))) || (s = json_str(json_get(j, "error"))))
        a->fn(a->ctx, &(agent_event){.type = EV_ITEM, .id = id, .kind = json_get(j, "note") ? ITEM_NOTE : ITEM_ERROR, .text = s});
}
/* If the app died while tools were running, their results are missing, and
 * the server refuses calls without one. */
static void close_calls(agent *a) {
    size_t results = 0, i = a->nmessages;
    while (i) {
        json *m = json_parse(a->messages[--i]);
        const char *role = json_str(json_get(m, "role"));
        bool tool = role && !strcmp(role, "tool");
        size_t k = 0;
        for (const json *c = json_first(json_get(m, "tool_calls")); c; c = c->next) if (++k > results) {
            const char *id = json_str(json_get(c, "id"));
            buf b = {0};
            buf_puts(&b, "{\"role\":\"tool\",\"tool_call_id\":");
            buf_json(&b, id ? id : "");
            buf_puts(&b, ",\"content\":\"error: interrupted, the app was closed\"}");
            push(a, buf_take(&b));
        }
        json_free(m);
        if (!tool) return;
        results++;
    }
}
static int by_id(const void *x, const void *y) {
    double a = json_num(json_get(*(json *const *)x, "id"), 0), b = json_num(json_get(*(json *const *)y, "id"), 0);
    return (a > b) - (a < b);
}
agent *agent_open(const char *file, int port, agent_event_fn fn, void *ctx, char err[ERR_MAX]) {
    chat_info info;
    char *text = chat_read(file, &info, err);
    if (!text) return NULL;
    agent *a = agent_new(info.folder, port, fn, ctx, err);
    if (a) {
        json **items = NULL;
        size_t n = 0;
        harness_free(a->h);
        a->h = harness_load(info.harness);
        truncate_to(a, 0);
        for (char *p = text, *nl; (nl = strchr(p, '\n')); p = nl + 1) { /* what follows the last newline was cut by a crash */
            *nl = 0;
            json *j = json_parse(p);
            const json *cut = json_get(j, "cut"), *stat = json_first(json_get(j, "stat"));
            if (json_get(j, "m") && !strncmp(p, "{\"m\":", 5)) {
                size_t len = strlen(p);
                p[len - 1] = 0;
                push(a, xstrdup(p + 5));
            } else if (cut) truncate_to(a, (size_t)json_num(cut, 0));
            else if (stat) {
                a->tokens = (int)stat->num;
                a->history_tokens = (int)json_num(stat->next, 0);
                a->unread = stat->next ? (size_t)json_num(stat->next->next, 0) : 0;
            } else if (json_num(json_get(j, "id"), 0) > 0) {
                items = xrealloc(items, (n + 1) * sizeof *items);
                items[n++] = j;
                j = NULL;
            }
            json_free(j);
        }
        if (!a->nmessages) start_history(a);
        if (n) qsort(items, n, sizeof *items, by_id); /* saved when finished, shown when started */
        for (size_t i = 0; i < n; i++) {
            replay(a, items[i]);
            int id = (int)json_num(json_get(items[i], "id"), 0);
            if (id >= a->next_id) a->next_id = id + 1;
            json_free(items[i]);
        }
        free(items);
        tell_status(a, false, 0);
        char why[ERR_MAX] = "", note[ERR_MAX + 64];
        a->file = xstrdup(file);
        if ((a->fd = chat_append_to(file, why)) < 0) {
            snprintf(note, sizeof note, "What follows cannot be saved: %s", why);
            say(a, ITEM_ERROR, note);
        }
        close_calls(a);
    }
    free(info.file); free(info.folder); free(info.title); free(info.harness);
    free(text);
    return a;
}
const char *agent_root(const agent *a) { return a->root; }

bool agent_busy(agent *a) {
    pthread_mutex_lock(&a->lock);
    bool busy = a->busy;
    pthread_mutex_unlock(&a->lock);
    return busy;
}
static void join(agent *a) { if (a->joinable) pthread_join(a->worker, NULL); a->joinable = false; }

static size_t longest_ticks(const char *s) {
    size_t best = 0;
    while (*s) { size_t n = strspn(s, "`"); if (n > best) best = n; s += n ? n : 1; }
    return best;
}

bool agent_send(agent *a, const char *text, attachment *files, size_t count, char err[ERR_MAX]) {
    if (agent_busy(a)) { snprintf(err, ERR_MAX, "The agent is already working"); return false; }
    if (a->h->problem) { snprintf(err, ERR_MAX, "This harness cannot be used. %s", a->h->problem); return false; }
    if (!text[strspn(text, " \t\r\n")] && !count) { snprintf(err, ERR_MAX, "Empty message"); return false; }
    if (count > ATTACH_MAX) { snprintf(err, ERR_MAX, "At most %d attachments per message", ATTACH_MAX); return false; }
    join(a);
    char title[128];
    title_of(text, files, count, title);
    start_saving(a, title);

    buf body = {0}, names = {0}, b = {0};
    buf_puts(&b, "{\"role\":\"user\",\"content\":[");
    buf_puts(&body, text);
    for (size_t i = 0; i < count; i++) {
        const attachment *f = &files[i];
        if (f->kind == ATTACH_IMAGE) {
            add_image(&b, f);
            attach_free(&a->given);
            a->given = (attachment){.kind = ATTACH_IMAGE, .name = xstrdup(f->name), .data = memcpy(xrealloc(NULL, f->len), f->data, f->len), .len = f->len};
            buf_printf(&names, "%s%s", names.len ? ", " : "", f->name);
        } else {
            int ticks = (int)longest_ticks(f->data) + 1;
            if (ticks < 3) ticks = 3;
            buf_printf(&body, "\n\nAttached file %s:\n", f->name);
            for (int k = 0; k < ticks; k++) buf_puts(&body, "`");
            buf_printf(&body, "\n%s\n", f->data);
            for (int k = 0; k < ticks; k++) buf_puts(&body, "`");
        }
    }
    if (names.len) buf_printf(&body, "\n\n(Attached images: %s)", names.p);
    buf_puts(&b, "{\"type\":\"text\",\"text\":");
    buf_json(&b, buf_str(&body));
    buf_puts(&b, "}]}");
    a->unread += body.len + count * 3000;      /* an image takes about 1000 tokens */
    push(a, buf_take(&b));
    buf_free(&body);
    buf_free(&names);

    free((char *)a->now.opening);
    a->now = a->next;
    a->now.opening = xstrdup(a->next.opening);
    if (a->h->think != THINK_UNSET) a->now.think = a->h->think;
    a->same_calls = 0;
    buf_free(&a->last_call);
    atomic_store(&a->stop, false);
    int id = new_id(a);
    a->fn(a->ctx, &(agent_event){.type = EV_ITEM, .id = id, .kind = ITEM_USER, .text = text, .files = files, .file_count = count});
    buf_printf(&b, "{\"id\":%d,\"user\":", id);
    buf_json(&b, text);
    buf_puts(&b, ",\"files\":[");
    for (size_t i = 0; i < count; i++) {
        buf_puts(&b, i ? ",{\"name\":" : "{\"name\":");
        buf_json(&b, files[i].name);
        if (files[i].kind == ATTACH_IMAGE) { buf_puts(&b, ",\"image\":\""); buf_base64(&b, files[i].data, files[i].len); buf_puts(&b, "\""); }
        buf_puts(&b, "}");
    }
    buf_puts(&b, "]}");
    save(a, &b);
    tell_status(a, true, 0);
    if (pthread_create(&a->worker, NULL, work, a)) abort();
    a->joinable = true;
    for (size_t i = 0; i < count; i++) attach_free(&files[i]);
    return true;
}

void agent_answer(agent *a, int id, bool allow) {
    pthread_mutex_lock(&a->lock);
    if (id && a->wait_id == id && a->answer < 0) { a->answer = allow; pthread_cond_broadcast(&a->cond); }
    pthread_mutex_unlock(&a->lock);
}
void agent_choose(agent *a, int id, unsigned picked, const char *other) {
    pthread_mutex_lock(&a->lock);
    if (id && a->wait_id == id && a->answer < 0) {
        a->answer = 1;
        a->picked = picked;
        free(a->other);
        a->other = other && other[strspn(other, " \t\r\n")] ? xstrdup(other) : NULL;
        pthread_cond_broadcast(&a->cond);
    }
    pthread_mutex_unlock(&a->lock);
}
void agent_stop(agent *a) {
    pthread_mutex_lock(&a->lock);
    atomic_store(&a->stop, true);
    pthread_cond_broadcast(&a->cond);
    pthread_mutex_unlock(&a->lock);
}
bool agent_reset(agent *a, char err[ERR_MAX]) {
    if (agent_busy(a)) { snprintf(err, ERR_MAX, "The agent is working: press Stop first"); return false; }
    join(a);
    stop_saving(a);                            /* the old chat stays on disk */
    start_history(a);
    attach_free(&a->given);
    a->tokens = a->history_tokens = 0;
    a->unread = 0;
    a->fn(a->ctx, &(agent_event){.type = EV_RESET});
    return true;
}
bool agent_set_harness(agent *a, const char *id, char err[ERR_MAX]) {
    if (agent_busy(a)) { snprintf(err, ERR_MAX, "The agent is working: press Stop first"); return false; }
    harness *h = harness_load(id);             /* id may be the one in a->h */
    join(a);
    harness_free(a->h);
    a->h = h;
    return agent_reset(a, err);
}
const harness *agent_harness(const agent *a) { return a->h; }
void agent_set_options(agent *a, const agent_options *o) {
    const char *s = o->opening ? o->opening : "";
    s += strspn(s, " \t\r\n");
    size_t n = strlen(s);                      /* a trailing space would derail the next token */
    while (n && strchr(" \t\r\n", s[n - 1])) n--;
    atomic_store(&a->auto_edit, o->auto_edit);
    char *opening = xstrdup(o->can_inject ? s : "");
    if (*opening) opening[n] = 0;
    free((char *)a->next.opening);
    a->next = *o;
    a->next.opening = opening;
}
void agent_free(agent *a) {
    if (!a) return;
    agent_stop(a);
    join(a);
    stop_saving(a);
    attach_free(&a->given);
    truncate_to(a, 0);
    free(a->messages);
    harness_free(a->h);
    free(a->root);
    free(a->dir);
    free(a->other);
    free((char *)a->now.opening);
    free((char *)a->next.opening);
    buf_free(&a->last_call);
    pthread_mutex_destroy(&a->lock);
    pthread_cond_destroy(&a->cond);
    free(a);
}
