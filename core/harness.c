#include "harness.h"
#include "mcp.h"
#include "tools.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define CHAIN_MAX 8                            /* one extending another */
#define TEXT_MAX (256 * 1024)
#define CONNECT_MS 120000                      /* npx and uvx may download first */
#define CALL_MS 600000

static char *dirs[2];                          /* the app's, the user's */
enum { SHIPPED, MINE };
void harness_dirs(const char *shipped, const char *mine) {
    harness_set(&dirs[SHIPPED], shipped);
    harness_set(&dirs[MINE], mine);
}
void harness_set(char **field, const char *value) {
    char *v = value ? xstrdup(value) : NULL;
    free(*field);
    *field = v;
}

/* ---- Small helpers ---- */

static bool valid_id(const char *s) {
    size_t n = strlen(s);
    return n && n <= 60 && *s != '-' && strspn(s, "abcdefghijklmnopqrstuvwxyz0123456789-") == n;
}
static bool valid_tool(const char *s) {
    size_t n = strlen(s);
    return n && n <= 64 && strspn(s, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == n;
}
static bool valid_param(const char *s) {       /* becomes a shell variable; capitals would reach PATH and the like */
    size_t n = strlen(s);
    return n && n <= 32 && !strchr("0123456789", *s) && strspn(s, "abcdefghijklmnopqrstuvwxyz0123456789_") == n;
}
static void add(char ***list, size_t *n, const char *s) {
    *list = xrealloc(*list, (*n + 1) * sizeof **list);
    (*list)[(*n)++] = xstrdup(s);
}
static bool has(char *const *list, size_t n, const char *s) {
    for (size_t i = 0; i < n; i++) if (!strcmp(list[i], s)) return true;
    return false;
}
static void drop(char **list, size_t *n, const char *s) {
    size_t k = 0;
    for (size_t i = 0; i < *n; i++) if (strcmp(list[i], s)) list[k++] = list[i]; else free(list[i]);
    *n = k;
}
static void free_all(char **list, size_t n) {
    for (size_t i = 0; i < n; i++) free(list[i]);
    free(list);
}
static void strings(const json *arr, char ***list, size_t *n) {
    for (const json *s = json_first(arr); s; s = s->next) if (json_str(s)) add(list, n, s->str);
}
static void command_clear(harness_command *c) { free(c->name); free(c->description); free(c->command); free_all(c->params, c->param_count); *c = (harness_command){0}; }
static void server_clear(harness_server *s) { free(s->command); free_all(s->tools, s->tool_count); *s = (harness_server){0}; }
static harness_command command_copy(const harness_command *c) {
    harness_command o = {.name = xstrdup(c->name), .description = xstrdup(c->description ? c->description : ""), .command = xstrdup(c->command), .ask = c->ask};
    for (size_t i = 0; i < c->param_count; i++) add(&o.params, &o.param_count, c->params[i]);
    return o;
}
static harness_server server_copy(const harness_server *s) {
    harness_server o = {.command = xstrdup(s->command), .ask = s->ask, .pictures = s->pictures};
    for (size_t i = 0; i < s->tool_count; i++) add(&o.tools, &o.tool_count, s->tools[i]);
    return o;
}
static void add_command(harness_file *f, harness_command c) {
    f->commands = xrealloc(f->commands, (f->command_count + 1) * sizeof c);
    f->commands[f->command_count++] = c;
}
static void add_server(harness_file *f, harness_server s) {
    f->servers = xrealloc(f->servers, (f->server_count + 1) * sizeof s);
    f->servers[f->server_count++] = s;
}
void harness_file_free(harness_file *f) {
    if (!f) return;
    free(f->folder); free(f->id); free(f->name); free(f->extends); free(f->icon); free(f->welcome); free(f->prompt); free(f->reasoning);
    free_all(f->tools, f->tool_count);
    free_all(f->without, f->without_count);
    for (size_t i = 0; i < f->command_count; i++) command_clear(&f->commands[i]);
    for (size_t i = 0; i < f->server_count; i++) server_clear(&f->servers[i]);
    free(f->commands);
    free(f->servers);
    free(f);
}

/* ---- Files ---- */

static bool path_of(int where, const char *id, const char *name, char out[PATH_MAX]) {
    return dirs[where] && snprintf(out, PATH_MAX, "%s/%s%s%s", dirs[where], id, name ? "/" : "", name ? name : "") < PATH_MAX;
}
void harness_folder(const char *id, char *out, size_t size) { snprintf(out, size, "%s/%s", dirs[MINE] ? dirs[MINE] : "", id); }
static char *text_of(int where, const char *id, const char *name) {
    char p[PATH_MAX], data[8192];
    int fd = path_of(where, id, name, p) ? open(p, O_RDONLY | O_CLOEXEC | O_NONBLOCK) : -1;
    if (fd < 0) return NULL;
    buf b = {0};
    ssize_t n = 0;
    while (b.len < TEXT_MAX && (n = read(fd, data, sizeof data)) > 0) buf_add(&b, data, (size_t)n);
    close(fd);
    char *s = n == 0 ? utf8_clean(buf_str(&b), b.len) : NULL;
    buf_free(&b);
    return s;
}
static bool there(int where, const char *id) {
    char p[PATH_MAX];
    return path_of(where, id, "harness.json", p) && !access(p, F_OK);
}
static bool asks(const json *j) { const char *s = json_str(json_get(j, "approval")); return !s || strcmp(s, "never"); }

static harness_file *read_from(int where, const char *id, char err[ERR_MAX]) {
    char *text = text_of(where, id, "harness.json"), *prompt = text_of(where, id, "prompt.md");
    json *j = text ? json_parse(text) : NULL;
    const char *name = json_str(json_get(j, "name")), *extends = json_str(json_get(j, "extends")), *icon = json_str(json_get(j, "icon")), *welcome = json_str(json_get(j, "welcome")), *reasoning = json_str(json_get(j, "reasoning"));
    harness_file *f = NULL;
    *err = 0;
    if (!text) snprintf(err, ERR_MAX, "The harness \"%.60s\" does not exist", id);
    else if (!j) snprintf(err, ERR_MAX, "%.60s/harness.json is not valid JSON", id);
    else if (!name || !*name) snprintf(err, ERR_MAX, "%.60s/harness.json has no name", id);
    else {
        f = xcalloc(1, sizeof *f);
        char at[PATH_MAX], real[PATH_MAX];
        if (path_of(where, id, NULL, at) && realpath(at, real)) f->folder = xstrdup(real);
        f->id = xstrdup(id);
        f->name = xstrdup(name);
        f->shipped = there(SHIPPED, id);
        f->mine = there(MINE, id);
        if (extends && *extends) f->extends = xstrdup(extends);
        if (icon && *icon) f->icon = xstrdup(icon);
        if (welcome && *welcome) f->welcome = xstrdup(welcome);
        if (json_get(j, "reasoning")) f->reasoning = xstrdup(reasoning ? reasoning : "?");
        size_t n = prompt ? strlen(prompt) : 0;
        while (n && strchr(" \t\r\n", prompt[n - 1])) prompt[--n] = 0;
        f->prompt = xstrdup(prompt ? prompt : "");
        strings(json_get(j, "tools"), &f->tools, &f->tool_count);
        strings(json_get(j, "without"), &f->without, &f->without_count);
        for (const json *c = json_first(json_get(j, "commands")); c; c = c->next) {
            const char *n1 = json_str(json_get(c, "name")), *d = json_str(json_get(c, "description")), *run = json_str(json_get(c, "command"));
            harness_command one = {.name = xstrdup(n1 ? n1 : ""), .description = xstrdup(d ? d : ""), .command = xstrdup(run ? run : ""), .ask = asks(c)};
            const json *ps = json_get(c, "parameters");
            for (const json *p = ps && ps->type == JSON_OBJ ? ps->child : NULL; p; p = p->next) {
                add(&one.params, &one.param_count, p->key);
                add(&one.params, &one.param_count, json_str(p) ? p->str : "");
            }
            add_command(f, one);
        }
        for (const json *s = json_first(json_get(j, "mcp")); s; s = s->next) {
            const char *run = json_str(json_get(s, "command"));
            harness_server one = {.command = xstrdup(run ? run : ""), .ask = asks(s), .pictures = json_get(s, "pictures") && json_get(s, "pictures")->num};
            strings(json_get(s, "tools"), &one.tools, &one.tool_count);
            add_server(f, one);
        }
    }
    json_free(j);
    free(text);
    free(prompt);
    return f;
}
harness_file *harness_read(const char *id, char err[ERR_MAX]) {
    if (!valid_id(id)) { snprintf(err, ERR_MAX, "The harness \"%.60s\" does not exist", id); return NULL; }
    return read_from(there(MINE, id) ? MINE : SHIPPED, id, err);
}

/* ---- Putting one together ---- */

static void tool_clear(harness_tool *t) { free(t->name); free(t->description); free(t->json); free(t->command); free(t->from); free(t->folder); }
static void remove_tool(harness *h, const char *name) {
    for (size_t i = 0; i < h->tool_count; i++) if (!strcmp(h->tools[i].name, name)) {
        tool_clear(&h->tools[i]);
        memmove(&h->tools[i], &h->tools[i + 1], (--h->tool_count - i) * sizeof *h->tools);
        return;
    }
}
static void put_tool(harness *h, harness_tool t) { /* one with the same name takes the place of the inherited one */
    for (size_t i = 0; i < h->tool_count; i++) if (!strcmp(h->tools[i].name, t.name)) { tool_clear(&h->tools[i]); h->tools[i] = t; return; }
    h->tools = xrealloc(h->tools, (h->tool_count + 1) * sizeof t);
    h->tools[h->tool_count++] = t;
}
const harness_tool *harness_find(const harness *h, const char *name) {
    for (size_t i = 0; i < h->tool_count; i++) if (!strcmp(h->tools[i].name, name)) return &h->tools[i];
    return NULL;
}
static void problem(harness *h, const char *fmt, const char *a, const char *b) __attribute__((format(printf, 2, 0)));
static void problem(harness *h, const char *fmt, const char *a, const char *b) {
    if (h->problem) return;                    /* the first one explains the others */
    buf t = {0};
    buf_printf(&t, fmt, a, b);
    h->problem = buf_take(&t);
}
static char *command_json(const harness_command *c) {
    buf b = {0};
    buf_puts(&b, "{\"type\":\"function\",\"function\":{\"name\":");
    buf_json(&b, c->name);
    buf_puts(&b, ",\"description\":");
    buf_json(&b, c->description);
    buf_puts(&b, ",\"parameters\":{\"type\":\"object\",\"properties\":{");
    for (size_t i = 0; i + 1 < c->param_count; i += 2) {
        if (i) buf_puts(&b, ",");
        buf_json(&b, c->params[i]);
        buf_puts(&b, ":{\"type\":\"string\",\"description\":");
        buf_json(&b, c->params[i + 1]);
        buf_puts(&b, "}");
    }
    buf_puts(&b, "}}}}");
    return buf_take(&b);
}
static char *quoted(const char *s) { return utf8_clean(s, strcspn(s, "\"")); }
static void apply(harness *h, const harness_file *f, bool last) {
    if (f->icon) harness_set(&h->icon, f->icon);
    if (f->welcome) harness_set(&h->welcome, f->welcome);
    if (f->reasoning) {
        static const char *const levels[] = {"off", "low", "high"};
        int k = 0;
        while (k < 3 && strcmp(levels[k], f->reasoning)) k++;
        if (k < 3) h->think = (think_level)k;
        else problem(h, "%s: reasoning must be off, low or high%s", f->name, "");
    }
    if (last) harness_set(&h->inherited, h->prompt ? h->prompt : "");
    if (*f->prompt) {
        buf b = {0};
        if (h->prompt && *h->prompt) buf_printf(&b, "%s\n\n", h->prompt);
        buf_puts(&b, f->prompt);
        free(h->prompt);
        h->prompt = buf_take(&b);
    }
    for (size_t i = 0; i < f->without_count; i++) remove_tool(h, f->without[i]);
    const char *description, *text;
    bool ask;
    for (size_t i = 0; i < f->tool_count; i++) {
        if (!tool_native(f->tools[i], &description, &text, &ask)) { problem(h, "%s: there is no built-in tool called \"%s\"", f->name, f->tools[i]); continue; }
        if (!harness_find(h, f->tools[i]))
            put_tool(h, (harness_tool){.kind = TOOL_NATIVE, .name = xstrdup(f->tools[i]), .description = quoted(description), .json = xstrdup(text), .ask = ask, .from = xstrdup(f->name)});
    }
    for (size_t i = 0; i < f->command_count; i++) {
        const harness_command *c = &f->commands[i];
        if (!valid_tool(c->name)) { problem(h, "%s: \"%s\" cannot be the name of a tool: use letters, digits, - and _", f->name, c->name); continue; }
        if (tool_native(c->name, &description, &text, &ask)) { problem(h, "%s: \"%s\" is already a built-in tool", f->name, c->name); continue; }
        if (!*c->command) problem(h, "%s: the tool \"%s\" has no command", f->name, c->name);
        for (size_t k = 0; k + 1 < c->param_count; k += 2)
            if (!valid_param(c->params[k])) problem(h, "%s: \"%s\" cannot be a parameter: use small letters, digits and _", f->name, c->params[k]);
        put_tool(h, (harness_tool){.kind = TOOL_COMMAND, .name = xstrdup(c->name), .description = xstrdup(c->description), .json = command_json(c), .command = xstrdup(c->command), .ask = c->ask, .from = xstrdup(f->name), .folder = xstrdup(f->folder ? f->folder : "")});
    }
    for (size_t i = 0; i < f->server_count; i++) {
        const harness_server *s = &f->servers[i];
        if (!*s->command) problem(h, "%s: an MCP server has no command%s", f->name, "");
        else if (!s->tool_count) problem(h, "%s: choose at least one tool of the MCP server \"%s\"", f->name, s->command);
        for (size_t k = 0; k < s->tool_count; k++) {
            if (tool_native(s->tools[k], &description, &text, &ask)) { problem(h, "%s: \"%s\" is already a built-in tool", f->name, s->tools[k]); continue; }
            if (!valid_tool(s->tools[k])) { problem(h, "%s: \"%s\" cannot be the name of a tool", f->name, s->tools[k]); continue; }
            put_tool(h, (harness_tool){.kind = TOOL_SERVER, .name = xstrdup(s->tools[k]), .description = xstrdup(""), .command = xstrdup(s->command), .ask = s->ask, .pictures = s->pictures, .from = xstrdup(f->name), .folder = xstrdup(f->folder ? f->folder : "")});
        }
    }
}
/* The one it extends: NULL with *err set when it cannot be read, or with *err empty when there is none. */
static harness_file *parent_of(const harness_file *f, char err[ERR_MAX]) {
    *err = 0;
    if (!f->extends) return NULL;
    if (!strcmp(f->extends, f->id)) return read_from(SHIPPED, f->id, err);
    return harness_read(f->extends, err);
}
harness *harness_preview(const harness_file *f) {
    harness *h = xcalloc(1, sizeof *h);
    const harness_file *chain[CHAIN_MAX] = {f};
    int n = 1;
    char err[ERR_MAX];
    h->id = xstrdup(f->id);
    h->name = xstrdup(f->name);
    h->think = THINK_UNSET;
    for (harness_file *p; (p = parent_of(chain[n - 1], err)); n++) {
        bool own = !strcmp(p->id, chain[n - 1]->id), again = n == CHAIN_MAX;
        for (int i = 0; i < n && !again; i++) again = !strcmp(p->id, chain[i]->id) && !(own && i == n - 1);
        if (own && p->extends && !strcmp(p->extends, p->id)) again = true;
        if (again) {
            if (n == CHAIN_MAX) problem(h, "%s: too many harnesses extend one another%s", f->name, "");
            else problem(h, "%s: it cannot extend \"%s\", which extends it", f->name, f->extends);
            harness_file_free(p);
            break;
        }
        chain[n] = p;
    }
    if (*err) problem(h, "%s: %s", chain[n - 1]->name, err);
    for (int i = n; i--;) {
        apply(h, chain[i], !i);
        if (i) harness_file_free((harness_file *)chain[i]);
    }
    if (!h->prompt) h->prompt = xstrdup("");
    if (!h->icon) h->icon = xstrdup("terminal");
    if (!h->welcome) h->welcome = xstrdup("What shall we do?");
    return h;
}
harness *harness_load(const char *id) {
    char err[ERR_MAX];
    harness_file *f = harness_read(id, err), empty = {.id = (char *)id, .name = (char *)id, .prompt = ""};
    harness *h = harness_preview(f ? f : &empty);
    if (!f) problem(h, "%s%s", err, "");
    harness_file_free(f);
    return h;
}

/* ---- Running the tools ---- */

typedef struct harness_server_link { char *command, *folder; mcp *link; } server_link;

void harness_free(harness *h) {
    if (!h) return;
    for (size_t i = 0; i < h->server_count; i++) { mcp_close(h->servers[i].link); free(h->servers[i].command); free(h->servers[i].folder); }
    for (size_t i = 0; i < h->tool_count; i++) tool_clear(&h->tools[i]);
    free(h->servers); free(h->tools);
    free(h->id); free(h->name); free(h->icon); free(h->welcome); free(h->inherited); free(h->prompt); free(h->problem);
    free(h);
}
extern char **environ;
/* Our environment with the PATH of the user's shell, and vars, "name=value". */
static char **environment(char *const *vars, size_t count) {
    size_t n = 0, k = 0;
    while (environ[n]) n++;
    char **env = xcalloc(n + count + 2, sizeof *env);
    buf path = {0};
    buf_printf(&path, "PATH=%s", tool_path());
    env[k++] = buf_take(&path);                /* the only one to free */
    for (size_t i = 0; i < count; i++) env[k++] = vars[i];
    for (size_t i = 0; i < n; i++) {
        bool ours = !strncmp(environ[i], "PATH=", 5);
        for (size_t v = 0; v < count; v++) if (!strncmp(environ[i], vars[v], strcspn(vars[v], "=") + 1)) ours = true;
        if (!ours) env[k++] = environ[i];
    }
    return env;
}
/* home: the folder of the harness, for the scripts that come with it. */
static mcp *open_server(const char *command, const char *home, const char *folder, atomic_bool *stop, char err[ERR_MAX]) {
    char *argv[] = {"/bin/bash", "-c", (char *)command, NULL};
    buf own = {0};
    buf_printf(&own, "HARNESS=%s", home ? home : "");
    char **env = environment(&own.p, 1);
    mcp *m = mcp_open(folder, argv, env, "/dev/null", CONNECT_MS, stop, err);
    buf_free(&own);
    free(env[0]);
    free(env);
    return m;
}
static bool same_server(const harness_tool *a, const harness_tool *b) {
    return a->kind == TOOL_SERVER && b->kind == TOOL_SERVER && !strcmp(a->command, b->command) && !strcmp(a->folder, b->folder);
}
static server_link *link_of(harness *h, const harness_tool *t) {
    for (size_t i = 0; i < h->server_count; i++) if (!strcmp(h->servers[i].command, t->command) && !strcmp(h->servers[i].folder, t->folder)) return &h->servers[i];
    h->servers = xrealloc(h->servers, (h->server_count + 1) * sizeof *h->servers);
    h->servers[h->server_count] = (server_link){.command = xstrdup(t->command), .folder = xstrdup(t->folder)};
    return &h->servers[h->server_count++];
}
typedef struct { harness *h; const harness_tool *from; } offered;
static void on_offer(void *ctx, const json *tool) {
    offered *o = ctx;
    const char *name = json_str(json_get(tool, "name")), *d = json_str(json_get(tool, "description"));
    for (size_t i = 0; name && i < o->h->tool_count; i++) {
        harness_tool *t = &o->h->tools[i];
        if (strcmp(t->name, name) || !same_server(t, o->from)) continue;
        const json *schema = json_get(tool, "inputSchema");
        buf b = {0};
        buf_puts(&b, "{\"type\":\"function\",\"function\":{\"name\":");
        buf_json(&b, name);
        buf_puts(&b, ",\"description\":");
        buf_json(&b, d ? d : "");
        buf_puts(&b, ",\"parameters\":");
        if (schema && schema->type == JSON_OBJ) json_write(&b, schema);
        else buf_puts(&b, "{\"type\":\"object\",\"properties\":{}}");
        buf_puts(&b, "}}");
        free(t->json);
        t->json = buf_take(&b);
        harness_set(&t->description, d ? d : "");
    }
}
void harness_connect(harness *h, const char *folder, atomic_bool *stop, buf *notes) {
    for (size_t i = 0; i < h->tool_count && !(stop && atomic_load(stop)); i++) {
        if (h->tools[i].kind != TOOL_SERVER) continue;
        const harness_tool *t = &h->tools[i];
        const char *command = t->command;
        server_link *s = link_of(h, t);
        if (s->link) continue;
        bool tried = false;                    /* once for each server, not for each of its tools */
        for (size_t k = 0; k < i; k++) if (same_server(&h->tools[k], t)) tried = true;
        if (tried) continue;
        char err[ERR_MAX] = "";
        for (size_t k = 0; k < h->tool_count; k++) if (same_server(&h->tools[k], t)) { free(h->tools[k].json); h->tools[k].json = NULL; }
        if (!(s->link = open_server(command, t->folder, folder, stop, err)) || !mcp_tools(s->link, CONNECT_MS, stop, on_offer, &(offered){h, t}, err)) {
            mcp_close(s->link);
            s->link = NULL;
            buf_printf(notes, "%sThe MCP server \"%s\" did not start, so its tools are missing: %s", notes->len ? "\n" : "", command, err);
            continue;
        }
        for (size_t k = 0; k < h->tool_count; k++) if (same_server(&h->tools[k], t) && !h->tools[k].json)
            buf_printf(notes, "%sThe MCP server \"%s\" has no tool called \"%s\"", notes->len ? "\n" : "", command, h->tools[k].name);
    }
}
void harness_tools_json(const harness *h, buf *out) {
    size_t n = 0;
    buf_puts(out, "[");
    for (size_t i = 0; i < h->tool_count; i++) if (h->tools[i].json) buf_printf(out, "%s%s", n++ ? "," : "", h->tools[i].json);
    buf_puts(out, "]");
}
static bool run_command(const harness_tool *t, const char *folder, const json *args, atomic_bool *stop, buf *text, char err[ERR_MAX]) {
    json *j = json_parse(t->json);
    const json *params = json_get(json_get(json_get(j, "function"), "parameters"), "properties");
    char **vars = NULL;
    size_t n = 0;
    bool ok = true;
    for (const json *p = params ? params->child : NULL; p && ok; p = p->next) { /* values reach the shell as variables, never as code */
        const json *v = json_get(args, p->key);
        buf b = {0};
        buf_printf(&b, "%s=", p->key);
        if (json_str(v)) buf_puts(&b, v->str);
        else if (v && v->type != JSON_NULL) json_write(&b, v);
        add(&vars, &n, b.p);
        buf_free(&b);
    }
    for (const json *v = args && args->type == JSON_OBJ ? args->child : NULL; v; v = v->next) if (!json_get(params, v->key)) {
        snprintf(err, ERR_MAX, "there is no parameter \"%.60s\"", v->key);
        ok = false;
    }
    if (ok) {
        buf own = {0};                         /* for the scripts that come with the harness */
        buf_printf(&own, "HARNESS=%s", t->folder ? t->folder : "");
        add(&vars, &n, own.p);
        buf_free(&own);
        char *argv[] = {"/bin/bash", "-c", t->command, NULL}, **env = environment(vars, n);
        char *s = tool_program(folder, argv, env, CALL_MS / 1000, stop, &ok);
        buf_puts(text, s);
        free(s);
        free(env[0]);
        free(env);
    }
    free_all(vars, n);
    json_free(j);
    return ok;
}
bool harness_run(harness *h, const harness_tool *t, const char *folder, const json *args, const attachment *given, atomic_bool *stop, buf *text, buf *picture, char err[ERR_MAX]) {
    *err = 0;
    if (t->kind == TOOL_COMMAND) return run_command(t, folder, args, stop, text, err);
    server_link *s = link_of(h, t);
    if (!s->link && !(s->link = open_server(t->command, t->folder, folder, stop, err))) return false; /* it had quit */
    buf a = {0}, meta = {0};
    json_write(&a, args);
    if (t->pictures && given && given->data) {
        buf_puts(&meta, "{\"ds4-gui/picture\":{\"mimeType\":\"image/jpeg\",\"data\":\"");
        buf_base64(&meta, given->data, given->len);
        buf_puts(&meta, "\"}}");
    }
    bool ok = mcp_call(s->link, t->name, a.p, meta.p, CALL_MS, stop, text, picture, err);
    buf_free(&a);
    buf_free(&meta);
    if (!ok && !mcp_alive(s->link)) { mcp_close(s->link); s->link = NULL; }
    return ok;
}
static void on_line(void *ctx, const json *tool) {
    const char *name = json_str(json_get(tool, "name")), *d = json_str(json_get(tool, "description"));
    if (d) d += strspn(d, " \t\r\n");
    if (name) buf_printf(ctx, "%s\t%.*s\n", name, d ? (int)strcspn(d, "\r\n") : 0, d ? d : "");
}
bool harness_ask_server(const char *command, const char *home, const char *folder, atomic_bool *stop, buf *lines, char err[ERR_MAX]) {
    mcp *m = open_server(command, home, folder, stop, err);
    bool ok = m && mcp_tools(m, CONNECT_MS, stop, on_line, lines, err);
    mcp_close(m);
    return ok;
}

/* ---- The list ---- */

static int by_place(const void *x, const void *y) { /* the app's first, then by name */
    const harness_entry *a = x, *b = y;
    int c = a->shipped != b->shipped ? b->shipped - a->shipped : strcasecmp(a->name, b->name);
    return c ? c : strcmp(a->id, b->id);
}
static void place(harness_entry *all, char **parents, const int *order, size_t n, bool *done, harness_entry *out, size_t *k, const char *parent, int depth) {
    for (size_t i = 0; i < n; i++) {
        size_t at = (size_t)order[i];
        if (done[at] || (parent ? !parents[at] || strcmp(parents[at], parent) : parents[at] != NULL)) continue;
        done[at] = true;
        all[at].depth = depth;
        out[(*k)++] = all[at];
        place(all, parents, order, n, done, out, k, all[at].id, depth + 1);
    }
}
size_t harness_list(harness_entry **out) {
    char **ids = NULL, err[ERR_MAX];
    size_t n = 0;
    for (int w = SHIPPED; w <= MINE; w++) {
        DIR *d = dirs[w] ? opendir(dirs[w]) : NULL;
        for (struct dirent *e; d && (e = readdir(d));) if (valid_id(e->d_name) && there(w, e->d_name) && !has(ids, n, e->d_name)) add(&ids, &n, e->d_name);
        if (d) closedir(d);
    }
    harness_entry *all = xcalloc(n + 1, sizeof *all), *sorted = xcalloc(n + 1, sizeof *sorted);
    char **parents = xcalloc(n + 1, sizeof *parents);
    int *order = xcalloc(n + 1, sizeof *order);
    bool *done = xcalloc(n + 1, sizeof *done);
    for (size_t i = 0; i < n; i++) {
        harness *h = harness_load(ids[i]);
        all[i] = (harness_entry){.id = xstrdup(ids[i]), .name = xstrdup(h->name), .icon = xstrdup(h->icon), .problem = h->problem ? xstrdup(h->problem) : NULL, .shipped = there(SHIPPED, ids[i]), .mine = there(MINE, ids[i])};
        harness_free(h);
    }
    qsort(all, n, sizeof *all, by_place);
    for (size_t i = 0; i < n; i++) {
        order[i] = (int)i;
        harness_file *f = harness_read(all[i].id, err);
        if (f && f->extends && !strcmp(f->extends, f->id)) { harness_file_free(f); f = read_from(SHIPPED, all[i].id, err); }
        if (f && f->extends && has(ids, n, f->extends)) parents[i] = xstrdup(f->extends);
        harness_file_free(f);
    }
    size_t k = 0;
    place(all, parents, order, n, done, sorted, &k, NULL, 0);
    for (size_t i = 0; i < n; i++) if (!done[i]) sorted[k++] = all[i]; /* they extend one another */
    for (size_t i = 0; i < n; i++) free(parents[i]);
    free(parents); free(order); free(done); free(all);
    free_all(ids, n);
    *out = sorted;
    return n;
}
void harness_list_free(harness_entry *e, size_t n) {
    for (size_t i = 0; i < n; i++) { free(e[i].id); free(e[i].name); free(e[i].icon); free(e[i].problem); }
    free(e);
}

/* ---- Editing ---- */

static char *new_id(const char *name) {
    char base[48], id[64];
    size_t n = 0;
    for (const char *s = name; *s && n < sizeof base - 1; s++) {
        char c = *s >= 'A' && *s <= 'Z' ? (char)(*s + 32) : *s;
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) base[n++] = c;
        else if (n && base[n - 1] != '-') base[n++] = '-';
    }
    while (n && base[n - 1] == '-') n--;
    base[n] = 0;
    if (!n) strcpy(base, "harness");
    snprintf(id, sizeof id, "%s", base);
    for (int i = 2; there(SHIPPED, id) || there(MINE, id); i++) snprintf(id, sizeof id, "%s-%d", base, i);
    return xstrdup(id);
}
harness_file *harness_new(const char *id, const char *name, bool customize, char err[ERR_MAX]) {
    harness_file *p = id ? harness_read(id, err) : NULL, *f;
    if (id && !p) return NULL;
    f = xcalloc(1, sizeof *f);
    f->id = customize ? xstrdup(id) : new_id(name);
    f->name = xstrdup(customize ? p->name : name);
    f->extends = id ? xstrdup(id) : NULL;
    f->prompt = xstrdup("");
    f->shipped = customize;
    harness_file_free(p);
    return f;
}
static void put_strings(buf *b, const char *key, char *const *list, size_t n) {
    if (!n) return;
    buf_printf(b, ",\n  \"%s\": [", key);
    for (size_t i = 0; i < n; i++) { if (i) buf_puts(b, ", "); buf_json(b, list[i]); }
    buf_puts(b, "]");
}
static void put_string(buf *b, const char *key, const char *s) {
    if (!s || !*s) return;
    buf_printf(b, ",\n  \"%s\": ", key);
    buf_json(b, s);
}
static bool write_file(const char *id, const char *name, const char *text, char err[ERR_MAX]) {
    char p[PATH_MAX], tmp[PATH_MAX];
    if (!path_of(MINE, id, name, p) || snprintf(tmp, sizeof tmp, "%s.new", p) >= (int)sizeof tmp) { snprintf(err, ERR_MAX, "path too long"); return false; }
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600); /* a command may hold a password */
    size_t n = strlen(text), at = 0;
    while (fd >= 0 && at < n) {
        ssize_t w = write(fd, text + at, n - at);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        at += (size_t)w;
    }
    bool ok = fd >= 0 && at == n;
    if (fd >= 0 && close(fd)) ok = false;
    if (ok && !rename(tmp, p)) return true;
    snprintf(err, ERR_MAX, "%s cannot be saved: %s", name, strerror(errno));
    unlink(tmp);
    return false;
}
bool harness_save(harness_file *f, char err[ERR_MAX]) {
    if (!f->name[strspn(f->name, " \t")]) { snprintf(err, ERR_MAX, "A harness needs a name"); return false; }
    harness *h = harness_preview(f);
    bool ok = !h->problem;
    if (!ok) snprintf(err, ERR_MAX, "%s", h->problem);
    harness_free(h);
    if (!ok) return false;
    buf b = {0};
    buf_puts(&b, "{\n  \"name\": ");
    buf_json(&b, f->name);
    put_string(&b, "extends", f->extends);
    put_string(&b, "icon", f->icon);
    put_string(&b, "welcome", f->welcome);
    put_string(&b, "reasoning", f->reasoning);
    put_strings(&b, "tools", f->tools, f->tool_count);
    put_strings(&b, "without", f->without, f->without_count);
    for (size_t i = 0; i < f->command_count; i++) {
        const harness_command *c = &f->commands[i];
        buf_printf(&b, "%s\n    { \"name\": ", i ? "," : ",\n  \"commands\": [");
        buf_json(&b, c->name);
        buf_puts(&b, ", \"description\": ");
        buf_json(&b, c->description);
        buf_puts(&b, ",\n      \"command\": ");
        buf_json(&b, c->command);
        for (size_t k = 0; k + 1 < c->param_count; k += 2) {
            buf_puts(&b, k ? ", " : ",\n      \"parameters\": { ");
            buf_json(&b, c->params[k]);
            buf_puts(&b, ": ");
            buf_json(&b, c->params[k + 1]);
        }
        buf_printf(&b, "%s, \"approval\": \"%s\" }%s", c->param_count ? " }" : "", c->ask ? "ask" : "never", i + 1 == f->command_count ? "\n  ]" : "");
    }
    for (size_t i = 0; i < f->server_count; i++) {
        const harness_server *s = &f->servers[i];
        buf_printf(&b, "%s\n    { \"command\": ", i ? "," : ",\n  \"mcp\": [");
        buf_json(&b, s->command);
        buf_puts(&b, ",\n      \"tools\": [");
        for (size_t k = 0; k < s->tool_count; k++) { if (k) buf_puts(&b, ", "); buf_json(&b, s->tools[k]); }
        buf_printf(&b, "]%s, \"approval\": \"%s\" }%s", s->pictures ? ", \"pictures\": true" : "", s->ask ? "ask" : "never", i + 1 == f->server_count ? "\n  ]" : "");
    }
    buf_puts(&b, "\n}\n");
    char p[PATH_MAX];
    if (path_of(MINE, f->id, NULL, p)) {
        for (char *s = p + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(p, 0700); *s = '/'; }
        mkdir(p, 0700);                        /* a failure shows in the next line */
    }
    ok = write_file(f->id, "prompt.md", f->prompt, err) && write_file(f->id, "harness.json", b.p, err);
    buf_free(&b);
    if (ok) f->mine = true;
    return ok;
}
void harness_switch_tool(harness_file *f, const char *tool, bool on) {
    drop(f->without, &f->without_count, tool);
    if (!on) {
        drop(f->tools, &f->tool_count, tool);
        harness_put_command(f, tool, NULL);
        for (size_t i = f->server_count; i--;) {
            drop(f->servers[i].tools, &f->servers[i].tool_count, tool);
            if (!f->servers[i].tool_count) harness_put_server(f, f->servers[i].command, NULL);
        }
    }
    harness *h = harness_preview(f);
    const harness_tool *t = harness_find(h, tool);
    if (!on && t) add(&f->without, &f->without_count, tool);
    if (on && !t) add(&f->tools, &f->tool_count, tool);
    harness_free(h);
}
void harness_put_command(harness_file *f, const char *old, const harness_command *c) {
    harness_command fresh = {0};
    char *gone = old ? xstrdup(old) : NULL;    /* old may belong to what is freed here */
    if (c) { fresh = command_copy(c); drop(f->without, &f->without_count, c->name); }
    size_t k = 0;
    bool placed = !c;
    for (size_t i = 0; i < f->command_count; i++) {
        bool same = (gone && !strcmp(f->commands[i].name, gone)) || (c && !strcmp(f->commands[i].name, fresh.name));
        if (!same) { f->commands[k++] = f->commands[i]; continue; }
        command_clear(&f->commands[i]);
        if (!placed) { f->commands[k++] = fresh; placed = true; }
    }
    f->command_count = k;
    if (!placed) add_command(f, fresh);
    free(gone);
}
void harness_put_server(harness_file *f, const char *old, const harness_server *s) {
    harness_server fresh = {0};
    char *gone = old ? xstrdup(old) : NULL;
    if (s) { fresh = server_copy(s); for (size_t i = 0; i < s->tool_count; i++) drop(f->without, &f->without_count, s->tools[i]); }
    size_t k = 0;
    bool placed = !s;
    for (size_t i = 0; i < f->server_count; i++) {
        bool same = (gone && !strcmp(f->servers[i].command, gone)) || (s && !strcmp(f->servers[i].command, fresh.command));
        if (!same) { f->servers[k++] = f->servers[i]; continue; }
        server_clear(&f->servers[i]);
        if (!placed) { f->servers[k++] = fresh; placed = true; }
    }
    f->server_count = k;
    if (!placed) add_server(f, fresh);
    free(gone);
}
