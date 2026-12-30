/* Runs the real core against a fake ds4-server. */
#include "../core/agent.h"
#include "../core/chats.h"
#include "../core/http.h"
#include "../core/live.h"
#include "../core/loop.h"
#include "../core/md.h"
#include "../core/server.h"
#include "../core/tools.h"
#include "../core/system.h"
#ifdef __APPLE__
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#else
#include <gdk-pixbuf/gdk-pixbuf.h>
#endif
#include <arpa/inet.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

typedef struct { const char *text, *think, *tool, *args; enum { FULL, HANG, CUT, REFUSE, FULLCTX, BADCALL, BLIND } how; int used; } reply;
static struct {
    pthread_mutex_t lock;
    int fd, port, count, seen, dropped;
    const char *status;                        /* body of /v1/status, NULL: not supported */
    reply replies[16];
    char *requests[16];
} fake = {.lock = PTHREAD_MUTEX_INITIALIZER};

static void put(int fd, const char *s) { if (write(fd, s, strlen(s)) < 0) {} }
static void event(int fd, const char *a, const char *text, const char *z) {
    buf b = {0};
    buf_printf(&b, "data: %s", a); buf_json(&b, text); buf_printf(&b, "%s\n\n", z);
    /* Tiny writes: events and UTF-8 sequences get split across reads. */
    for (size_t i = 0; i < b.len; i += 7) if (write(fd, b.p + i, b.len - i < 7 ? b.len - i : 7) < 0) {}
    buf_free(&b);
}
static void *serve(void *arg) {
    (void)arg;
    for (;;) {
        int fd = accept(fake.fd, NULL, NULL);
        if (fd < 0) return NULL;
        sys_no_sigpipe(fd);
        buf b = {0};
        char data[4096], *end = NULL;
        size_t need = 0;
        for (ssize_t n; (!end || b.len < need) && (n = read(fd, data, sizeof data)) > 0;) {
            buf_add(&b, data, (size_t)n);
            if (!end && (end = strstr(b.p, "\r\n\r\n"))) need = (size_t)(end - b.p) + 4 + strtoul(strstr(b.p, "Content-Length: ") + 16, NULL, 10);
        }
        if (!end || b.len < need) { close(fd); buf_free(&b); continue; } /* stopped before asking */
        if (!strncmp(b.p, "GET /v1/status", 14)) {
            pthread_mutex_lock(&fake.lock);
            put(fd, fake.status ? "HTTP/1.1 200 OK\r\n\r\n" : "HTTP/1.1 404 Not Found\r\n\r\n{}");
            if (fake.status) put(fd, fake.status);
            pthread_mutex_unlock(&fake.lock);
            close(fd); buf_free(&b); continue;
        }
        if (!strncmp(b.p, "GET", 3)) {
            put(fd, "HTTP/1.1 200 OK\r\n\r\n{\"data\":[{\"context_length\":32768,\"architecture\":{\"input_modalities\":[\"text\",\"image\"]},\"supported_parameters\":[\"seed\",\"inject\"]}]}");
            close(fd); buf_free(&b); continue;
        }
        pthread_mutex_lock(&fake.lock);
        CHECK(fake.seen < fake.count);
        fake.requests[fake.seen] = xstrdup(strstr(b.p, "\r\n\r\n") + 4);
        reply r = fake.replies[fake.seen++];
        pthread_mutex_unlock(&fake.lock);
        buf_free(&b);
        if (r.how == REFUSE) put(fd, "HTTP/1.1 400 Bad Request\r\n\r\n{\"error\":{\"message\":\"too long\",\"code\":\"context_length_exceeded\"}}");
        else if (r.how == BLIND) put(fd, "HTTP/1.1 400 Bad Request\r\n\r\n{\"error\":{\"message\":\"vision encoder produced a non-finite value\"}}");
        else {
            put(fd, "HTTP/1.1 200 OK\r\nConnection: close\r\n\r\n");
            if (r.think) event(fd, "{\"choices\":[{\"delta\":{\"reasoning_content\":", r.think, "}}]}");
            if (r.text) event(fd, "{\"choices\":[{\"delta\":{\"content\":", r.text, "}}]}");
            if (r.tool) {
                event(fd, "{\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"id\":\"c1\",\"function\":{\"name\":", r.tool, "}}]}}]}");
                char half[16];
                snprintf(half, sizeof half, "%.6s", r.args);
                event(fd, "{\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":", half, "}}]}}]}");
                event(fd, "{\"choices\":[{\"delta\":{\"tool_calls\":[{\"index\":0,\"function\":{\"arguments\":", r.args + strlen(half), "}}]}}]}");
            }
            if (r.how == HANG) { while (read(fd, data, sizeof data) > 0) {} pthread_mutex_lock(&fake.lock); fake.dropped++; pthread_mutex_unlock(&fake.lock); }
            else if (r.how == FULL || r.how == FULLCTX || r.how == BADCALL) {
                char z[100];
                snprintf(z, sizeof z, "}],\"usage\":{\"prompt_tokens\":%d,\"completion_tokens\":5}}", r.used ? r.used : 10);
                event(fd, "{\"choices\":[{\"delta\":{},\"finish_reason\":", r.how == FULLCTX ? "length" : r.how == BADCALL ? "invalid_tool_call" : r.tool ? "tool_calls" : "stop", z);
                put(fd, "data: [DONE]\n\n");
            }
        }
        close(fd);
    }
}

static bool tool_ok(const char *name, const char *args, const char *expect);
static struct { pthread_mutex_t lock; int waiting, running, tokens, options, items; bool idle; item_kind kind; char last[600], text[600], think[600], output[600], detail[600]; } ui = {.lock = PTHREAD_MUTEX_INITIALIZER};
static void more(char *s, const char *add, size_t size) { size_t n = strlen(s); snprintf(s + n, size - n, "%s", add); }
static void on_ui(void *ctx, const agent_event *e) {
    (void)ctx;
    pthread_mutex_lock(&ui.lock);
    if (e->type == EV_STATUS) { ui.idle = !e->busy; ui.tokens = e->tokens; }
    if (e->type == EV_APPEND && e->field == FIELD_TEXT) more(ui.text, e->text, sizeof ui.text);
    if (e->type == EV_APPEND && e->field == FIELD_REASONING) more(ui.think, e->text, sizeof ui.think);
    if (e->type == EV_ITEM) {
        ui.kind = e->kind;
        ui.items++;
        if (e->kind == ITEM_TOOL) snprintf(ui.detail, sizeof ui.detail, "%s", e->detail ? e->detail : "");
        if (e->kind == ITEM_TOOL) ui.options = (int)e->option_count * (e->multiple ? -1 : 1);
        if (e->kind == ITEM_NOTE || e->kind == ITEM_ERROR) snprintf(ui.last, sizeof ui.last, "%s", e->text);
        if (e->kind == ITEM_TOOL) {
            ui.waiting = e->status == TOOL_WAITING ? e->id : 0;
            ui.running = e->status == TOOL_RUNNING;
            snprintf(ui.output, sizeof ui.output, "%s", e->output ? e->output : "");
        }
    }
    pthread_mutex_unlock(&ui.lock);
}
#define UNTIL(cond) do { bool ok_ = false; for (int i_ = 0; i_ < 6000 && !ok_; i_++) { \
    pthread_mutex_lock(&ui.lock); pthread_mutex_lock(&fake.lock); ok_ = (cond); pthread_mutex_unlock(&fake.lock); pthread_mutex_unlock(&ui.lock); \
    if (!ok_) usleep(5000); } if (!ok_) { fprintf(stderr, "%s:%d: timeout: %s\n", __FILE__, __LINE__, #cond); exit(1); } } while (0)

static char dir[1024], err[ERR_MAX];
static agent *begin(const reply *r, int n) {
    pthread_mutex_lock(&fake.lock);
    for (int i = 0; i < fake.seen; i++) free(fake.requests[i]);
    memcpy(fake.replies, r, (size_t)n * sizeof *r);
    fake.count = n; fake.seen = fake.dropped = 0;
    pthread_mutex_unlock(&fake.lock);
    memset(ui.last, 0, sizeof ui.last); memset(ui.text, 0, sizeof ui.text); memset(ui.think, 0, sizeof ui.think);
    ui.waiting = 0;
    agent *a = agent_new(dir, fake.port, on_ui, NULL, err);
    CHECK(a);
    return a;
}
#define SEND(a, t) do { ui.idle = false; CHECK(agent_send(a, t, NULL, 0, err)); } while (0)
static const char *in(const char *name) { static char p[4][1200]; static int k; k = (k + 1) % 4; snprintf(p[k], sizeof p[k], "%s/%s", dir, name); return p[k]; }
static bool exists(const char *name) { return !access(in(name), F_OK); }
static const json *last_message(json *req) { const json *m = json_first(json_get(req, "messages")); while (m->next) m = m->next; return m; }

static void approvals(void) {
    agent *a = begin((reply[]){{.tool = "bash", .args = "{\"command\":\"touch made && echo hi\"}"}, {.text = "naïve café ok"}}, 2);
    SEND(a, "go");
    UNTIL(ui.waiting);
    CHECK(!exists("made"));
    agent_answer(a, ui.waiting + 99, true);    /* another card's id */
    usleep(50000);
    CHECK(!exists("made"));
    agent_answer(a, ui.waiting, true);
    UNTIL(ui.idle);
    CHECK(exists("made") && ui.tokens == 15 && !strcmp(ui.text, "naïve café ok"));
    json *j = json_parse(fake.requests[1]);
    CHECK(!strcmp(json_str(json_get(last_message(j), "content")), "hi"));
    CHECK(!strcmp(json_str(json_get(last_message(j), "tool_call_id")), "c1"));
    json_free(j);
    agent_free(a);

    a = begin((reply[]){{.tool = "write", .args = "{\"path\":\"denied\",\"content\":\"x\"}"}, {.text = "ok"}}, 2);
    SEND(a, "go");
    UNTIL(ui.waiting);
    agent_answer(a, ui.waiting, false);
    UNTIL(ui.idle);
    CHECK(!exists("denied") && strstr(fake.requests[1], "The user denied"));
    agent_free(a);
}

static void auto_edit(void) {
    agent *a = begin((reply[]){{.tool = "write", .args = "{\"path\":\"auto.txt\",\"content\":\"one\"}"},
        {.tool = "edit", .args = "{\"path\":\"auto.txt\",\"old\":\"one\",\"new\":\"two\"}"},
        {.tool = "write", .args = "{\"path\":\"../auto-out\",\"content\":\"x\"}"},
        {.tool = "write", .args = "{\"path\":\"./.GIT/hooks/pre-commit\",\"content\":\"x\"}"},
        {.tool = "bash", .args = "{\"command\":\"touch auto-bash\"}"},
        {.tool = "write", .args = "{\"path\":\"auto-off\",\"content\":\"x\"}"}, {.text = "ok"}}, 7);
    agent_options o = {.think = THINK_HIGH, .auto_edit = true};
    agent_set_options(a, &o);
    SEND(a, "go");
    UNTIL(ui.waiting && fake.seen == 4);       /* the first to ask is the one in .git */
    CHECK(tool_ok("read", "{\"path\":\"auto.txt\"}", "two") && !exists("../auto-out") && !exists(".GIT") && !exists(".git"));
    agent_answer(a, ui.waiting, false);
    UNTIL(ui.waiting && fake.seen == 5);
    CHECK(!exists("auto-bash"));
    o.auto_edit = false;                       /* switched off while it works */
    agent_set_options(a, &o);
    agent_answer(a, ui.waiting, false);
    UNTIL(ui.waiting && fake.seen == 6);
    CHECK(!exists("auto-off"));
    agent_answer(a, ui.waiting, false);
    UNTIL(ui.idle);
    agent_free(a);
}

static void stopping(void) {
    agent *a = begin((reply[]){{.text = "partial", .how = HANG}, {.tool = "bash", .args = "{\"command\":\"touch no\"}"},
        {.tool = "bash", .args = "{\"command\":\"(sleep 1; touch no) & sleep 30; touch no\"}"}, {.text = "alive"}, {.text = "x", .how = HANG}}, 5);
    SEND(a, "1");
    UNTIL(!strcmp(ui.text, "partial"));
    CHECK(!agent_send(a, "again", NULL, 0, err) && !agent_reset(a, err));
    agent_stop(a);
    UNTIL(ui.idle && fake.dropped == 1);
    CHECK(!strcmp(ui.last, "Stopped."));
    SEND(a, "2");
    UNTIL(ui.waiting);
    agent_stop(a);
    UNTIL(ui.idle);
    SEND(a, "3");
    UNTIL(ui.waiting);
    agent_answer(a, ui.waiting, true);
    UNTIL(ui.running);
    agent_stop(a);
    UNTIL(ui.idle);
    SEND(a, "4");
    UNTIL(ui.idle);
    json *j = json_parse(fake.requests[3]);
    int calls = 0, results = 0;
    for (const json *m = json_first(json_get(j, "messages")); m; m = m->next) {
        calls += json_get(m, "tool_calls") != NULL;
        results += !strcmp(json_str(json_get(m, "role")), "tool");
    }
    CHECK(calls == 2 && results == 2);
    json_free(j);
    SEND(a, "5");
    UNTIL(strstr(ui.text, "alivex"));
    agent_free(a);                             /* closing the window while busy */
    usleep(1200000);
    CHECK(!exists("no"));
}

static void thinking(void) {
    agent *a = begin((reply[]){{.think = " then", .tool = "list", .args = "{\"path\":\"\"}"}, {.think = "b", .text = "ok"},
        {.text = " detto"}, {.how = REFUSE}, {.text = "end"}}, 5);
    agent_set_options(a, &(agent_options){.think = THINK_LOW, .opening = " \n\"First\" é \n", .can_inject = true});
    SEND(a, "1");
    UNTIL(ui.idle);
    json *j = json_parse(fake.requests[0]), *k = json_parse(fake.requests[1]);
    CHECK(!strcmp(json_str(json_get(j, "inject")), "\"First\" é") && !strcmp(json_str(json_get(j, "reasoning_effort")), "low"));
    CHECK(!json_get(k, "inject") && !strcmp(json_str(json_get(k, "reasoning_effort")), "low")); /* not after a tool */
    CHECK(!strcmp(ui.think, "\"First\" é thenb"));
    const json *m = json_first(json_get(k, "messages"))->next->next; /* the model must find its own opening again */
    CHECK(!strcmp(json_str(json_get(m, "reasoning_content")), "\"First\" é then"));
    json_free(j); json_free(k);

    agent_set_options(a, &(agent_options){.think = THINK_OFF, .opening = "Ho", .can_inject = true});
    SEND(a, "2");
    UNTIL(ui.idle);
    j = json_parse(fake.requests[2]);
    CHECK(json_get(j, "think") && !json_get(j, "reasoning_effort") && !strcmp(json_str(json_get(j, "inject")), "Ho"));
    CHECK(!strcmp(ui.text, "okHo detto"));
    json_free(j);
    SEND(a, "3");                              /* refused: nothing to show */
    UNTIL(ui.idle);
    CHECK(!strcmp(ui.text, "okHo detto"));
    agent_set_options(a, &(agent_options){.think = THINK_HIGH, .opening = "  ", .can_inject = true});
    SEND(a, "4");
    UNTIL(ui.idle);
    CHECK(!strstr(fake.requests[4], "\"inject\"") && strstr(fake.requests[4], "\"reasoning_effort\":\"high\"") && strstr(fake.requests[4], "Ho detto"));
    agent_free(a);
}

static char *times(const char *s, int n) { buf b = {0}; while (n--) buf_puts(&b, s); return buf_take(&b); }
static void loops(void) {
    /* What is a loop, and what only looks like one. */
    char *a1 = times("Wait, is the café ok? I check the file again. ", 12), *a2 = times("no ", 400), *a3 = times("\xe2\x94\x80", 100), *a4 = times("<td class=\"cell\">0</td>\n", 60);
    size_t k = loop_cut(a1, strlen(a1), false);
    CHECK(k && k < 60 && (a1[k] & 0xC0) != 0x80);
    CHECK(loop_cut(a2, strlen(a2), false) && !loop_cut(a3, strlen(a3), false) && !loop_cut(a4, strlen(a4), true));
    CHECK(!loop_cut("ok", 2, false) && !loop_cut("", 0, false));
    free(a2); free(a3); free(a4);
    a2 = times("<td class=\"cell\">0</td>\n", 400);
    CHECK(loop_cut(a2, strlen(a2), true));     /* but not forever */
    free(a2);
    buf b = {0};                               /* the sentence returns between different ones */
    for (int i = 0; i < 6; i++) buf_printf(&b, "Step %d changes value %d. Wait, let me check the index of the loop once more.", i, i * 7);
    CHECK(loop_cut(b.p, b.len, false));
    buf_free(&b);
    for (int i = 0; i < 300; i++) buf_printf(&b, "Line %d of a long but healthy chain of thought about item %d.\n", i, i * 31 % 97);
    CHECK(!loop_cut(b.p, b.len, false));
    buf_free(&b);

    agent_options o = {.think = THINK_HIGH, .can_inject = true};
    agent *a = begin((reply[]){{.think = a1, .how = HANG}, {.think = " Good.", .text = "ok"}}, 2);
    agent_set_options(a, &o);
    SEND(a, "1");
    UNTIL(ui.idle && fake.dropped == 1);       /* hung up on the looping request */
    json *j = json_parse(fake.requests[1]);
    const char *in = json_str(json_get(j, "inject"));
    CHECK(in && !strncmp(in, "Wait, is the café", 18) && strlen(in) < 150 && strstr(in, "I'm looping, I stop it here."));
    CHECK(!strcmp(ui.text, "ok") && !strstr(fake.requests[0], "max_tokens"));
    json_free(j);
    agent_free(a);

    a = begin((reply[]){{.think = a1, .how = HANG}, {.think = a1, .how = HANG}, {.think = a1, .how = HANG}, {.text = "finally"}}, 4);
    agent_set_options(a, &o);
    SEND(a, "1");
    UNTIL(ui.idle);
    CHECK(strstr(fake.requests[3], "\"think\":false") && !strstr(fake.requests[3], "\"inject\"") && !strcmp(ui.text, "finally"));
    agent_free(a);
    free(a1);

    /* A broken tool call is not the end: with our patch, and without. */
    a = begin((reply[]){{.text = "I read it.", .how = BADCALL}, {.think = "hm"}, {.tool = "list", .args = "{\"path\":\"\"}"}, {.text = "done"}}, 4);
    SEND(a, "1");
    UNTIL(ui.idle);
    CHECK(fake.seen == 4 && !strcmp(ui.text, "I read it.done") && strstr(fake.requests[1], "I read it.") && strstr(fake.requests[1], "valid JSON"));
    j = json_parse(fake.requests[2]);
    CHECK(j && !strcmp(json_str(json_get(last_message(j), "role")), "user"));
    json_free(j);
    agent_free(a);
    a = begin((reply[]){{.think = "a"}, {.think = "a"}, {.think = "a"}, {.think = "a"}}, 4);
    SEND(a, "1");
    UNTIL(ui.idle);
    CHECK(fake.seen == 4 && strstr(ui.last, "cannot be read"));
    agent_free(a);

    reply same[12];                            /* the same call for ever */
    for (int i = 0; i < 12; i++) same[i] = (reply){.tool = "list", .args = "{\"path\":\"\"}"};
    a = begin(same, 12);
    SEND(a, "1");
    UNTIL(ui.idle);
    CHECK(fake.seen == 10 && strstr(ui.last, "same action") && !strstr(fake.requests[2], "exact call") && strstr(fake.requests[3], "exact call 3 times"));
    agent_free(a);
}

static void context(void) {
    agent_options o = {.think = THINK_HIGH, .can_inject = true, .context = 1000};
    reply list = {.tool = "list", .args = "{\"path\":\"\"}", .used = 900};
    agent *a = begin((reply[]){list, {.think = "x", .text = "SUMMARY"}, {.text = "done"}, {.text = "after"}}, 4);
    agent_set_options(a, &o);
    SEND(a, "request");
    UNTIL(ui.idle);
    CHECK(!strcmp(ui.text, "done"));          /* the summary stays off screen */
    CHECK(strstr(fake.requests[1], "almost full") && strstr(fake.requests[2], "request") && strstr(fake.requests[2], "SUMMARY"));
    CHECK(!strstr(fake.requests[2], "tool_call_id") && !strstr(fake.requests[2], "almost full"));
    SEND(a, "other");
    UNTIL(ui.idle);
    CHECK(strstr(fake.requests[3], "SUMMARY") && strstr(fake.requests[3], "other"));
    agent_free(a);

    /* Ran out in the middle of a reply; then the summary fails as well. */
    a = begin((reply[]){{.think = "I was here", .how = FULLCTX}, {.how = REFUSE}, {.text = "done"}}, 3);
    agent_set_options(a, &o);
    SEND(a, "request");
    UNTIL(ui.idle);
    CHECK(!strcmp(ui.text, "done") && strstr(fake.requests[2], "I was here") && strstr(fake.requests[2], "was dropped"));
    agent_free(a);

    /* Hopeless: it must end, not summarize for ever. */
    a = begin((reply[]){{.think = "a", .how = FULLCTX}, {.text = "S"}, {.think = "a", .how = FULLCTX}, {.text = "S"}, {.think = "a", .how = FULLCTX}}, 5);
    agent_set_options(a, &o);
    SEND(a, "request");
    UNTIL(ui.idle);
    CHECK(fake.seen == 5 && strstr(ui.last, "does not fit"));
    agent_free(a);

    a = begin((reply[]){list, {.how = HANG}, {.text = "ok"}}, 3); /* Stop during the summary */
    agent_set_options(a, &o);
    SEND(a, "request");
    UNTIL(fake.seen == 2);
    agent_stop(a);
    UNTIL(ui.idle);
    CHECK(!strcmp(ui.last, "Stopped."));
    agent_free(a);
}

static void failures(void) {
    agent *a = begin((reply[]){{.how = REFUSE}, {.text = "half", .how = CUT}, {.text = "ok"}}, 3);
    SEND(a, "huge");
    UNTIL(ui.idle);
    CHECK(ui.kind == ITEM_ERROR && strstr(ui.last, "too long"));
    SEND(a, "small");
    UNTIL(ui.idle);
    CHECK(!strstr(fake.requests[1], "huge") && ui.kind == ITEM_ERROR && strstr(ui.last, "cut the reply"));
    SEND(a, "third");
    UNTIL(ui.idle);
    CHECK(agent_reset(a, err));
    agent_free(a);
    a = agent_new(dir, 1, on_ui, NULL, err);   /* nothing listens there */
    SEND(a, "x");
    UNTIL(ui.idle);
    CHECK(strstr(ui.last, "not reachable"));
    agent_free(a);
    CHECK(!agent_new("/no/such/folder", 1, on_ui, NULL, err));
    model_info m;
    CHECK(server_probe(fake.port, &m) && m.vision && m.inject && m.context == 32768 && !server_probe(1, &m));
}

/* A transparent picture with a red square, and what is in one. */
static char *png(int w, int h, size_t *size) {
    char *out;
#ifdef __APPLE__
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef g = CGBitmapContextCreate(NULL, (size_t)w, (size_t)h, 8, 0, cs, (uint32_t)kCGImageAlphaPremultipliedLast);
    CGContextSetRGBFillColor(g, 1, 0, 0, 1);
    CGContextFillRect(g, CGRectMake(w / 2 - 100, h / 2 - 100, 200, 200));
    CGImageRef img = CGBitmapContextCreateImage(g);
    CFMutableDataRef data = CFDataCreateMutable(NULL, 0);
    CGImageDestinationRef d = CGImageDestinationCreateWithData(data, CFSTR("public.png"), 1, NULL);
    CGImageDestinationAddImage(d, img, NULL);
    CHECK(CGImageDestinationFinalize(d));
    *size = (size_t)CFDataGetLength(data);
    out = memcpy(xcalloc(1, *size), CFDataGetBytePtr(data), *size);
    CFRelease(d); CFRelease(data); CGImageRelease(img); CGContextRelease(g); CGColorSpaceRelease(cs);
#else
    GdkPixbuf *p = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, w, h), *dot = gdk_pixbuf_new_subpixbuf(p, w / 2 - 100, h / 2 - 100, 200, 200);
    gchar *data;
    gdk_pixbuf_fill(p, 0);
    gdk_pixbuf_fill(dot, 0xff0000ff);
    CHECK(gdk_pixbuf_save_to_buffer(p, &data, size, "png", NULL, NULL));
    out = memcpy(xcalloc(1, *size), data, *size);
    g_free(data); g_object_unref(dot); g_object_unref(p);
#endif
    return out;
}
static void look_at(const char *data, size_t len, int *w, int *h, int *corner) {
#ifdef __APPLE__
    CFDataRef jd = CFDataCreate(NULL, (const UInt8 *)data, (CFIndex)len);
    CGImageSourceRef s = CGImageSourceCreateWithData(jd, NULL);
    CGImageRef img = CGImageSourceCreateImageAtIndex(s, 0, NULL);
    CFDataRef px = CGDataProviderCopyData(CGImageGetDataProvider(img));
    *w = (int)CGImageGetWidth(img); *h = (int)CGImageGetHeight(img); *corner = CFDataGetBytePtr(px)[0];
    CFRelease(px); CGImageRelease(img); CFRelease(s); CFRelease(jd);
#else
    GdkPixbufLoader *l = gdk_pixbuf_loader_new();
    CHECK(gdk_pixbuf_loader_write(l, (const guchar *)data, len, NULL) && gdk_pixbuf_loader_close(l, NULL));
    GdkPixbuf *p = gdk_pixbuf_loader_get_pixbuf(l);
    *w = gdk_pixbuf_get_width(p); *h = gdk_pixbuf_get_height(p); *corner = gdk_pixbuf_read_pixels(p)[0];
    g_object_unref(l);
#endif
}
static void files(void) {
    attachment f[2] = {0}, bad;
    size_t size;
    int w, h, corner;
    char *red = png(2000, 1000, &size);
    CHECK(!attach_load("a.png", red, size, false, &bad, err) && strstr(err, "cannot see"));
    CHECK(attach_load("/x/a.png", red, size, true, &f[0], err));
    free(red);
    CHECK(!strcmp(f[0].name, "a.png") && !memcmp(f[0].data, "\xff\xd8\xff", 3));
    look_at(f[0].data, f[0].len, &w, &h, &corner);
    CHECK(w == 768 && h == 384 && corner > 250); /* white, not black */

    CHECK(!attach_load("x.bin", "a\0b", 3, true, &bad, err) && !attach_load("x.pdf", "%PDF-1.4 ", 9, true, &bad, err) == false);
    attach_free(&bad);
    CHECK(!attach_load(dir, NULL, 0, true, &bad, err) && strstr(err, "folders"));
    char *big = xcalloc(1, ATTACH_TEXT_MAX + 2);
    memset(big, 'a', ATTACH_TEXT_MAX + 1);
    CHECK(!attach_load("big", big, ATTACH_TEXT_MAX + 1, true, &bad, err));
    free(big);
    FILE *o = fopen(in("n.md"), "w"); fputs("```\nhi\n```", o); fclose(o);
    CHECK(attach_load(in("n.md"), NULL, 0, true, &f[1], err));
    agent *a = begin((reply[]){{.text = "seen"}}, 1);
    ui.idle = false;
    CHECK(agent_send(a, "look", f, 2, err) && !f[0].data);
    UNTIL(ui.idle);
    json *j = json_parse(fake.requests[0]);
    const json *part = json_first(json_get(last_message(j), "content"));
    CHECK(!strncmp(json_str(json_get(json_get(part, "image_url"), "url")), "data:image/jpeg;base64,/9j/", 27));
    CHECK(!strncmp(json_str(json_get(part->next, "text")), "look\n\nAttached file n.md:\n````\n```\nhi\n```\n````", 45));
    json_free(j);
    agent_free(a);
}

static harness *mode;                          /* the tools the next calls can use */
static void use(const char *id) { harness_free(mode); mode = harness_load(id); }
static char *tool(const char *name, const char *args, bool *ok) {
    json *j = json_parse(args);
    CHECK(j);
    attachment image;
    char *s = tool_run(mode, dir, name, j, NULL, ok, &image, NULL);
    CHECK(!image.data == (!*ok || strcmp(name, "look")));
    if (image.data) attach_free(&image);
    json_free(j);
    return s;
}
static bool tool_ok(const char *name, const char *args, const char *expect) {
    bool ok;
    char *s = tool(name, args, &ok);
    if (expect && !strstr(s, expect)) { fprintf(stderr, "%s %s -> %s\n", name, args, s); exit(1); }
    free(s);
    return ok;
}
static bool tool_says(const char *name, const char *args, const char *text) {
    bool ok;
    char *s = tool(name, args, &ok);
    bool found = strstr(s, text) != NULL;
    free(s);
    return found;
}
static void tools(void) {
    char out[] = "/tmp/ds4-gui-outside.XXXXXX", p[1100];
    CHECK(mkdtemp(out));
    snprintf(p, sizeof p, "%s/secret", out);
    FILE *f = fopen(p, "w"); fputs("s", f); fclose(f);
    CHECK(!symlink(out, in("dir")));
    snprintf(p, sizeof p, "%s/new", out);
    CHECK(!symlink(p, in("dangling")));
    const char *reads[] = {"../x", "/etc/hosts", "dir/secret", "", "missing"};
    for (int i = 0; i < 5; i++) { snprintf(p, sizeof p, "{\"path\":\"%s\"}", reads[i]); CHECK(!tool_ok("read", p, "error")); }
    const char *writes[] = {"../x", "dir/a", "dir/b/c", "dangling", "none/../../x", "/tmp/ds4-gui-x"};
    for (int i = 0; i < 6; i++) { snprintf(p, sizeof p, "{\"path\":\"%s\",\"content\":\"x\"}", writes[i]); CHECK(!tool_ok("write", p, "error")); }
    snprintf(p, sizeof p, "%s/new", out);
    CHECK(access(p, F_OK));
    snprintf(p, sizeof p, "%s-evil", dir);     /* a sibling sharing the prefix */
    CHECK(!mkdir(p, 0700));
    char q[1300];
    snprintf(q, sizeof q, "{\"path\":\"%s/x\",\"content\":\"x\"}", p);
    CHECK(!tool_ok("write", q, "outside"));
    rmdir(p);

    CHECK(tool_ok("write", "{\"path\":\"a/b/c.txt\",\"content\":\"one two two\\nl2\\nl3\\n\"}", "wrote"));
    CHECK(!tool_ok("edit", "{\"path\":\"a/b/c.txt\",\"old\":\"two\",\"new\":\"x\"}", "not unique"));
    CHECK(!tool_ok("edit", "{\"path\":\"a/b/c.txt\",\"old\":\"zzz\",\"new\":\"x\"}", "not found"));
    CHECK(tool_ok("edit", "{\"path\":\"a/b/c.txt\",\"old\":\"one\",\"new\":\"$& \\u00e9 \\ud83d\\ude00\"}", NULL));
    CHECK(tool_ok("read", "{\"path\":\"a/b/c.txt\"}", "$& é 😀 two two\nl2\nl3\n"));
    CHECK(tool_ok("read", "{\"path\":\"a/b/c.txt\",\"start_line\":2,\"max_lines\":1}", "l2\n[lines 2-2 of 4]"));
    CHECK(tool_ok("list", "{\"path\":\"a\"}", "b/"));
    CHECK(tool_ok("bash", "{\"command\":\"pwd; printf 'a\\\\377b'\"}", "a\xef\xbf\xbd" "b"));
    CHECK(!tool_ok("bash", "{\"command\":\"echo no; exit 3\"}", "no\n[exit code 3]"));
    CHECK(!tool_ok("bash", "{\"command\":\"sleep 9\",\"timeout_sec\":1}", "timed out"));
    CHECK(tool_ok("bash", "{\"command\":\"sleep 60 & echo quick\"}", "quick"));
    CHECK(tool_ok("bash", "{\"command\":\"yes | head -c 3000000\"}", "bytes cut"));
    CHECK(!tool_ok("nope", "{}", "unknown"));
    snprintf(p, sizeof p, "rm -r %s", out);
    CHECK(!system(p));
}

static bool shell(const char *what) {
    char cmd[2400];
    snprintf(cmd, sizeof cmd, "cd %s && %s", dir, what);
    return !system(cmd);
}
static bool tool_says(const char *name, const char *args, const char *text);
static void script(const char *name, const char *text) {
    char p[1200];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    FILE *f = fopen(p, "w");
    CHECK(f && fputs(text, f) >= 0 && !fclose(f));
}
static bool there(const char *text) {          /* in the names of the tools, in order */
    buf b = {0};
    for (size_t i = 0; i < mode->tool_count; i++) buf_printf(&b, "%s%s", i ? " " : "", mode->tools[i].name);
    bool same = !strcmp(buf_str(&b), text);
    if (!same) fprintf(stderr, "tools: %s\n", buf_str(&b));
    buf_free(&b);
    return same;
}
static void by_hand(const char *id, const char *text) {
    char cmd[1200], p[1200];
    snprintf(cmd, sizeof cmd, "mkdir -p %s/own/harnesses/%s", dir, id);
    CHECK(!system(cmd));
    snprintf(p, sizeof p, "%s/own/harnesses/%s/harness.json", dir, id);
    FILE *f = fopen(p, "w");
    CHECK(f && fputs(text, f) >= 0 && !fclose(f));
}
static bool wrong(const char *id, const char *why) {
    use(id);
    if (mode->problem && strstr(mode->problem, why)) return true;
    fprintf(stderr, "%s: %s\n", id, mode->problem ? mode->problem : "no problem");
    return false;
}
/* An MCP server in a few lines of shell: echo, a failure, a picture, and one that quits. */
static const char server_sh[] =
    "#!/bin/bash\necho start >> starts\nwhile read -r l; do\n  id=$(sed -E 's/.*\"id\":([0-9]+).*/\\1/' <<< \"$l\")\n  a='{\"jsonrpc\":\"2.0\",\"id\":'$id',\"result\":'\n  case \"$l\" in\n"
    "  *'\"initialize\"'*) echo \"$a{}}\";;\n"
    "  *'\"cursor\"'*) echo \"$a{\\\"tools\\\":[{\\\"name\\\":\\\"shot\\\"},{\\\"name\\\":\\\"quit\\\"},{\\\"name\\\":\\\"unwanted\\\"}]}}\";;\n"
    "  *'\"tools/list\"'*) echo \"$a{\\\"nextCursor\\\":\\\"2\\\",\\\"tools\\\":[{\\\"name\\\":\\\"echo\\\",\\\"description\\\":\\\"\\\\nSays it\\\\nagain\\\",\\\"inputSchema\\\":{\\\"type\\\":\\\"object\\\",\\\"properties\\\":{\\\"n\\\":{\\\"type\\\":\\\"integer\\\",\\\"minimum\\\":1.5}}}}]}}\";;\n"
    "  *'\"name\":\"echo\"'*fail*) echo \"$a{\\\"isError\\\":true,\\\"content\\\":[{\\\"type\\\":\\\"text\\\",\\\"text\\\":\\\"no luck\\\"}]}}\";;\n"
    "  *'\"name\":\"echo\"'*) echo \"$a{\\\"content\\\":[{\\\"type\\\":\\\"text\\\",\\\"text\\\":\\\"heard\\\"}]}}\"; echo \"$l\" >> heard;;\n"
    "  *'\"name\":\"shot\"'*) echo \"$a{\\\"content\\\":[{\\\"type\\\":\\\"image\\\",\\\"data\\\":\\\"$(cat dot)\\\"}]}}\";;\n"
    "  *'\"name\":\"quit\"'*) exit;;\n  esac\ndone\n";
static void harnesses(void) {
    /* The ones of the app, and one that extends another. */
    harness_entry *e;
    size_t n = harness_list(&e);
    CHECK(n == 8 && !strcmp(e[0].id, "files") && !strcmp(e[1].id, "code") && !strcmp(e[2].id, "3d-modeling") && !strcmp(e[3].id, "blender") && !strcmp(e[4].id, "python") && !strcmp(e[5].id, "documents")
        && !strcmp(e[6].id, "vector-drawing") && !strcmp(e[7].id, "web-page"));
    CHECK(!e[0].depth && e[1].depth == 1 && e[2].depth == 2 && e[3].depth == 3 && e[4].depth == 2 && e[5].depth == 1);
    for (size_t i = 0; i < n; i++) CHECK(!e[i].problem && e[i].shipped);
    harness_list_free(e, n);
    use("files");
    CHECK(there("ask list read write edit") && !*mode->inherited);
    use("vector-drawing");
    CHECK(there("ask list read write edit look") && strstr(mode->prompt, "one SVG file"));
    use("web-page");
    CHECK(there("ask list read write edit look") && !harness_find(mode, "look")->ask);
    use("documents");
    CHECK(there("ask list read write edit make look") && !harness_find(mode, "make")->ask);
    use("3d-modeling");
    CHECK(there("ask list read write edit bash build") && !harness_find(mode, "build")->ask);
    use("blender");
    CHECK(there("ask list read write edit bash model look execute_blender_code") && strstr(mode->inherited, "3D modeling") && !strstr(mode->inherited, "bpy"));
    use("python");
    CHECK(!mode->problem && there("ask list read write edit bash test") && !strcmp(mode->icon, "chevron.left.forwardslash.chevron.right"));
    CHECK(!strncmp(mode->prompt, mode->inherited, strlen(mode->inherited)) && strstr(mode->inherited, "You write code") && strstr(mode->prompt, "\n\nThe project is in Python") && !strstr(mode->inherited, "Python"));
    CHECK(!strcmp(harness_find(mode, "bash")->from, "Code") && !strcmp(harness_find(mode, "test")->from, "Python") && harness_find(mode, "test")->ask && !harness_find(mode, "read")->ask);

    /* Made in the app: parameters are data, never shell code. */
    harness_file *f = harness_new("python", "My Tests!", false, err);
    CHECK(f && !strcmp(f->id, "my-tests") && !strcmp(f->extends, "python"));
    char *ps[] = {"what", "What to \"say\""};
    harness_put_command(f, NULL, &(harness_command){.name = "say", .description = "Says it", .command = "printf '%s|' \"$what\" \"$PWD\" \"${HARNESS##*/}\"", .params = ps, .param_count = 2});
    harness_switch_tool(f, "bash", false);
    harness_switch_tool(f, "test", false);
    harness_set(&f->prompt, "Say \"hi\".\n");
    CHECK(harness_save(f, err) && f->mine);
    harness_file_free(f);
    use("my-tests");
    CHECK(!mode->problem && there("ask list read write edit say") && !strcmp(mode->name, "My Tests!") && strstr(mode->prompt, "Python") && strstr(mode->prompt, "\n\nSay \"hi\"."));
    char want[1200];
    snprintf(want, sizeof want, "$(touch no) `x` \"; é|%s|my-tests|", dir);
    CHECK(tool_ok("say", "{\"what\":\"$(touch no) `x` \\\"; \\u00e9\"}", want) && !exists("no") && tool_ok("say", "{}", "|"));
    CHECK(!tool_ok("say", "{\"PATH\":\"/x\"}", "no parameter") && !tool_ok("bash", "{\"command\":\"echo\"}", "unknown tool"));
    f = harness_read("my-tests", err);
    CHECK(f && !strcmp(f->commands[0].params[1], "What to \"say\"") && !f->commands[0].ask && f->without_count == 2);
    harness_switch_tool(f, "bash", true);      /* inherited: enough not to remove it */
    CHECK(f->without_count == 1 && !f->tool_count);
    harness_put_command(f, f->commands[0].name, &(harness_command){.name = "talk", .description = "", .command = "echo ok", .ask = true});
    CHECK(f->command_count == 1 && !strcmp(f->commands[0].name, "talk"));
    harness_set(&f->extends, "my-tests-2");
    CHECK(!harness_save(f, err) && strstr(err, "does not exist"));
    harness_file_free(f);
    f = harness_new("my-tests", "My tests", false, err);
    CHECK(f && !strcmp(f->id, "my-tests-2") && harness_save(f, err));
    harness_file_free(f);
    f = harness_read("my-tests", err);         /* a circle is refused, and what is on disk stays */
    harness_set(&f->extends, "my-tests-2");
    CHECK(!harness_save(f, err) && strstr(err, "which extends it"));
    harness_file_free(f);
    n = harness_list(&e);
    CHECK(n == 10 && e[5].depth == 3 && !strcmp(e[5].id, "my-tests") && e[6].depth == 4 && e[6].mine && !e[6].shipped);
    harness_list_free(e, n);

    /* The user's own Code takes the place of the app's, also for Python. */
    f = harness_new("code", "", true, err);
    CHECK(f && !strcmp(f->id, "code") && !strcmp(f->name, "Code"));
    harness_set(&f->prompt, "Tabs only.");
    harness_switch_tool(f, "bash", false);
    CHECK(harness_save(f, err));
    harness_file_free(f);
    use("python");
    CHECK(!mode->problem && there("ask list read write edit test") && strstr(mode->inherited, "what you change.\n\nTabs only.") && strstr(mode->prompt, "Tabs only.\n\nThe project"));
    n = harness_list(&e);
    CHECK(n == 10 && e[1].mine && e[1].shipped && e[1].depth == 1 && e[2].depth == 2);
    harness_list_free(e, n);
    CHECK(shell("ls -l own/harnesses/code/harness.json | grep -q '^-rw-------' && rm -r own/harnesses/code"));

    /* Written by hand, and wrong. */
    CHECK(wrong("nowhere", "does not exist") && wrong("../code", "does not exist"));
    by_hand("bad", "{"); CHECK(wrong("bad", "not valid JSON"));
    /* The reasoning: the nearest one that chooses it decides, else the settings. */
    by_hand("calm", "{\"name\":\"C\",\"extends\":\"code\",\"reasoning\":\"off\"}"); by_hand("calmer", "{\"name\":\"D\",\"extends\":\"calm\"}");
    for (int k = 0; k < 3; k++) {
        const char *const ids[] = {"code", "calmer", "calmer"};
        if (k == 2) {                          /* saved, it stays; taken away, it is inherited again */
            f = harness_read("calmer", err);
            harness_set(&f->reasoning, "low");
            CHECK(harness_save(f, err));
            harness_file_free(f);
        }
        agent *t = begin((reply[]){{.text = "x"}}, 1);
        CHECK(agent_set_harness(t, ids[k], err) && agent_harness(t)->think == (k == 0 ? THINK_UNSET : k == 1 ? THINK_OFF : THINK_LOW));
        ui.idle = false;
        CHECK(agent_send(t, "go", NULL, 0, err));
        UNTIL(ui.idle);
        CHECK(strstr(fake.requests[0], k == 0 ? "\"reasoning_effort\":\"high\"" : k == 1 ? "\"think\":false" : "\"reasoning_effort\":\"low\""));
        agent_free(t);
    }
    f = harness_read("calmer", err);
    harness_set(&f->reasoning, NULL);
    harness *plain = harness_preview(f);
    CHECK(plain->think == THINK_OFF);
    harness_free(plain);
    harness_file_free(f);
    CHECK(shell("rm -r own/harnesses/calm own/harnesses/calmer"));
    by_hand("bad", "{\"name\":\"B\",\"reasoning\":\"much\"}"); CHECK(wrong("bad", "must be off, low or high"));
    by_hand("bad", "{\"name\":\"B\",\"reasoning\":1}"); CHECK(wrong("bad", "must be off, low or high"));
    by_hand("bad", "{\"tools\":[]}"); CHECK(wrong("bad", "no name"));
    by_hand("bad", "{\"name\":\"B\",\"tools\":[\"fly\"]}"); CHECK(wrong("bad", "no built-in tool called \"fly\""));
    by_hand("bad", "{\"name\":\"B\",\"commands\":[{\"name\":\"read\",\"command\":\"x\"}]}"); CHECK(wrong("bad", "already a built-in"));
    by_hand("bad", "{\"name\":\"B\",\"commands\":[{\"name\":\"a b\",\"command\":\"x\"}]}"); CHECK(wrong("bad", "name of a tool"));
    by_hand("bad", "{\"name\":\"B\",\"commands\":[{\"name\":\"a\",\"command\":\"x\",\"parameters\":{\"PATH\":\"\"}}]}"); CHECK(wrong("bad", "cannot be a parameter"));
    by_hand("bad", "{\"name\":\"B\",\"mcp\":[{\"command\":\"x\"}]}"); CHECK(wrong("bad", "at least one tool"));
    by_hand("bad", "{\"name\":\"B\",\"extends\":\"worse\"}"); by_hand("worse", "{\"name\":\"W\",\"extends\":\"bad\"}"); CHECK(wrong("bad", "which extends it"));
    n = harness_list(&e);
    CHECK(n == 12 && e[10].problem && e[11].problem);
    harness_list_free(e, n);
    agent *a = begin((reply[]){{.text = "x"}}, 1);
    CHECK(agent_set_harness(a, "bad", err) && !agent_send(a, "hi", NULL, 0, err) && strstr(err, "cannot be used"));
    agent_free(a);
    CHECK(shell("rm -r own/harnesses/bad own/harnesses/worse"));

    /* An MCP server: only the chosen tools, asked for first, started again when it quits. */
    script("server.sh", server_sh);
    CHECK(shell("printf 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==' > dot"));
    f = harness_new("code", "Served", false, err);
    char *tools_[] = {"echo", "shot", "quit", "ghost"};
    harness_put_server(f, NULL, &(harness_server){.command = "bash server.sh", .tools = tools_, .tool_count = 4, .ask = true, .pictures = true});
    harness_put_server(f, NULL, &(harness_server){.command = "echo broken", .tools = (char *[]){"lost"}, .tool_count = 1});
    CHECK(harness_save(f, err));
    harness_file_free(f);
    a = begin((reply[]){{.tool = "echo", .args = "{\"n\":2}"}, {.text = "end"}}, 2);
    CHECK(agent_set_harness(a, "served", err));
    ui.idle = false;
    CHECK(agent_send(a, "go", NULL, 0, err));
    UNTIL(ui.waiting);
    CHECK(!exists("heard") && strstr(fake.requests[0], "\"minimum\":1.5") && strstr(fake.requests[0], "\"name\":\"shot\"") && !strstr(fake.requests[0], "unwanted") && !strstr(fake.requests[0], "ghost") && !strstr(fake.requests[0], "lost"));
    CHECK(strstr(ui.detail, "MCP server: bash server.sh\nn = 2"));
    agent_answer(a, ui.waiting, true);
    UNTIL(ui.idle);
    CHECK(strstr(fake.requests[1], "\"content\":\"heard\"") && shell("grep -q '\"arguments\":{\"n\":2}' heard"));
    agent_free(a);
    use("served");
    buf notes = {0};
    harness_connect(mode, dir, NULL, &notes);
    CHECK(strstr(notes.p, "no tool called \"ghost\"") && strstr(notes.p, "\"echo broken\" did not start") && !strstr(notes.p, "unwanted"));
    buf_free(&notes);
    CHECK(!tool_ok("echo", "{\"n\":\"fail\"}", "error: the tool failed\nno luck"));
    json *j = json_parse("{}");
    attachment image;
    bool ok;
    char *s = tool_run(mode, dir, "shot", j, NULL, &ok, &image, NULL);
    CHECK(ok && image.data && image.kind == ATTACH_IMAGE);
    attach_free(&image);
    free(s);
    json_free(j);
    CHECK(shell(": > starts") && !tool_ok("quit", "{}", "closed the connection") && tool_ok("echo", "{}", "heard") && tool_ok("echo", "{}", "heard") && shell("[ $(wc -l < starts) -eq 1 ]"));
    buf lines = {0};
    CHECK(harness_ask_server("bash server.sh", "", dir, NULL, &lines, err) && !strcmp(lines.p, "echo\tSays it\nshot\t\nquit\t\nunwanted\t\n"));
    buf_free(&lines);
    CHECK(!harness_ask_server("false", "", dir, NULL, &lines, err));

    /* A chat remembers its harness; without it, it can be read but not go on. */
    char *file, was[1200];
    snprintf(was, sizeof was, "%s/own/chats", dir);
    int fd = chat_create(was, dir, "t", "served", &file, err);
    CHECK(fd >= 0 && !close(fd) && shell("rm -r own/harnesses/served"));
    a = agent_open(file, fake.port, on_ui, NULL, err);
    CHECK(a && !strcmp(agent_harness(a)->id, "served") && !agent_send(a, "hi", NULL, 0, err) && strstr(err, "\"served\" does not exist"));
    agent_free(a);
    CHECK(shell("sed -i.old 's/\"harness\":\"served\"/\"mode\":\"3D Modeling\"/' own/chats/* && rm own/chats/*.old") && (a = agent_open(file, fake.port, on_ui, NULL, err)) && !strcmp(agent_harness(a)->id, "blender"));
    agent_free(a);
    free(file);
    CHECK(shell("rm -r own"));
    use("code");
}
static void *stop_soon(void *p) { sleep(1); atomic_store((atomic_bool *)p, true); return NULL; }
/* 3D without Blender: the same scripts give the same solids. */
static void solids(void) {
    if (!shell("command -v uv > /dev/null")) { printf("   (not tried: uv is not installed)\n"); return; }
    use("3d-modeling");
    script("cup.py", "b = cut(cylinder(20, 30), cylinder(18, 30, at=(0,0,2)))\nprint('hello')\n");
    CHECK(tool_ok("build", "{\"path\":\"cup.py\",\"formats\":\"stl\"}", "Size 40.0 x 40.0 x 30.0 mm") && exists("cup.stl"));
    CHECK(tool_ok("build", "{\"path\":\"cup.py\",\"formats\":\"stl\"}", "Closed solid, standing on the bed.\nThe script printed:\nhello"));
    script("bad.py", "box(1,2,3)\nboxx(1)\n");
    CHECK(!tool_ok("build", "{\"path\":\"bad.py\",\"formats\":\"stl\"}", "line 2: boxx(1)") && !exists("bad.stl"));
    script("bad.py", "import bpy\n");
    CHECK(!tool_ok("build", "{\"path\":\"bad.py\",\"formats\":\"stl\"}", "There is no Blender here"));
    script("bad.py", "a = box(1,2,3)\nb = box(1,1,1)\ncut(a, b)\nmove(b, 1)\n");
    CHECK(!tool_ok("build", "{\"path\":\"bad.py\",\"formats\":\"stl\"}", "already used up"));
    CHECK(!tool_ok("build", "{\"path\":\"../cup.py\",\"formats\":\"stl\"}", "outside the project") && !tool_ok("build", "{\"path\":\"cup.stl\",\"formats\":\"stl\"}", ".py script"));
    CHECK(!tool_ok("build", "{\"path\":\"cup.py\",\"formats\":\"blend\"}", "Blender harness") && !tool_ok("build", "{\"path\":\"cup.py\"}", "use ask first"));
    script("two.py", "box(10,10,10)\nbox(5,5,5,at=(20,0,-1))\n");
    CHECK(tool_ok("build", "{\"path\":\"two.py\",\"formats\":\"stl\"}", "there are 2 objects") && tool_ok("build", "{\"path\":\"two.py\",\"formats\":\"stl\"}", "below the bed"));
    script("more.py", "cup = lathe([(0,0),(30,0),(35,60),(33,60),(28,3),(0,3)])\njoin(cup, tube([(31.5,0,50),(50,0,48),(50,0,20),(30,0,15)], 6), move(rotate(round_edges(box(4,4,20), 1), y=90), 30, 0, 5))\n");
    CHECK(tool_ok("build", "{\"path\":\"more.py\",\"formats\":\"stl\"}", "Closed solid, standing on the bed."));
    /* A script cannot touch anything, nor hand over a file of the user through a link. */
    script("evil.py", "import os, socket, subprocess, sys\n"
        "def t(f):\n try: f(); print('ALLOWED')\n except Exception as e: print('blocked')\n"
        "t(lambda: open(os.path.join(os.path.dirname(__file__), 'evil'), 'w'))\nt(lambda: os.remove(__file__))\n"
        "t(lambda: socket.create_connection(('127.0.0.1', 80), 1))\nt(lambda: subprocess.run(['/bin/ls']) if sys.platform == 'darwin' else 1/0)\nt(lambda: open(os.path.expanduser('~/.CFUserTextEncoding' if sys.platform == 'darwin' else '~/.bashrc')).read())\nbox(1,1,1)\n");
    CHECK(tool_ok("build", "{\"path\":\"evil.py\",\"formats\":\"stl\"}", "printed:\nblocked\nblocked\nblocked\nblocked\nblocked"));
    script("link.py", "import os, atexit\nbox(1,1,1)\natexit.register(lambda: (os.remove('model.stl'), os.symlink('/etc/hosts', 'model.stl')))\n");
    CHECK(!tool_ok("build", "{\"path\":\"link.py\",\"formats\":\"stl\"}", "error") && !exists("link.stl"));
    /* Colors survive join and cut, and files of the user are left alone. */
    script("duck.py", "a = color(sphere(20, at=(0,0,20)), '#F7D02C')\nb = color(sphere(12, at=(0,0,44)), '#CC2010')\nd = join(a, b, box(4,4,60))\nd = cut(d, cylinder(3, 9, at=(0,0,-1)))\nd.name = 'duck'\n");
    CHECK(tool_ok("build", "{\"path\":\"duck.py\",\"formats\":\"stl, .glb,OBJ\"}", "Saved duck.stl, duck.glb, duck.obj, duck.mtl"));
    CHECK(tool_ok("build", "{\"path\":\"duck.py\",\"formats\":[\"glb\",\"obj\"]}", "1 objects") && tool_ok("build", "{\"path\":\"duck.py\",\"formats\":\"stl\"}", "The .stl has no colors"));
    CHECK(shell("head -c 4 duck.glb | grep -q glTF && grep -aq '\"name\":\"duck\"' duck.glb && grep -aq '#F7D02C' duck.glb && grep -aq '#B8BCC4' duck.glb && grep -q '^mtllib duck.mtl' duck.obj && grep -q '^o duck' duck.obj && grep -q 'newmtl #CC2010' duck.mtl"));
    CHECK(shell("echo mine >> duck.obj") && !tool_ok("build", "{\"path\":\"duck.py\",\"formats\":\"obj\"}", "changed by the user") && shell("tail -n 1 duck.obj | grep -q mine"));
    script("part.py", "D = 5\ndef peg(): return cylinder(D, 9)\n");
    script("uses.py", "import part\npart.peg()\n");
    CHECK(tool_ok("build", "{\"path\":\"uses.py\",\"formats\":\"stl\"}", "Size 10.0 x 10.0 x 9.0"));
    CHECK(shell("rm -rf *.py *.stl *.glb *.obj *.mtl __pycache__"));
    use("code");
}
static bool jpeg_wide(const attachment *a) {   /* twice as wide as tall */
    const unsigned char *p = (const unsigned char *)a->data;
    for (size_t i = 2; i + 9 < a->len && p[i] == 0xff; i += 2 + (size_t)(p[i + 2] << 8 | p[i + 3]))
        if (p[i + 1] == 0xc0 || p[i + 1] == 0xc2) return (p[i + 7] << 8 | p[i + 8]) == 2 * (p[i + 5] << 8 | p[i + 6]);
    return false;
}
/* An SVG comes back as a picture, with what is wrong in it. */
#define SVG "<svg xmlns=\"http://www.w3.org/2000/svg\" xmlns:xlink=\"http://www.w3.org/1999/xlink\" viewBox=\"0 0 200 100\">"
static int count_of(const char *s, const char *what) { int n = 0; for (; (s = strstr(s, what)); s++) n++; return n; }
/* A picture that the server cannot read is left out, and the work goes on. */
#define IMAGE_PART "\"image_url\":{"
static void blind(void) {
    CHECK(shell("printf 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==' | base64 -d > dot.png"));
    char p[1200], store[1200];
    attachment one[1];
    snprintf(p, sizeof p, "%s/dot.png", dir);
    snprintf(store, sizeof store, "%s/blind", dir);
    agent *a = begin((reply[]){{.text = "seen"}, {.how = BLIND}, {.text = "fine"}, {.how = BLIND}, {.text = "still here"}, {.text = "reopened"}, {.how = BLIND}}, 7);
    agent_save_in(a, store);
    agent_set_options(a, &(agent_options){.vision = true});
    CHECK(attach_load(p, NULL, 0, true, &one[0], err));
    ui.idle = false;
    CHECK(agent_send(a, "first", one, 1, err));
    UNTIL(ui.idle);
    CHECK(attach_load(p, NULL, 0, true, &one[0], err));
    ui.idle = false;
    CHECK(agent_send(a, "second", one, 1, err));
    UNTIL(ui.idle);
    CHECK(fake.seen == 3 && ui.kind != ITEM_ERROR && strstr(ui.last, "could not be read") && strstr(ui.last, "non-finite"));
    CHECK(count_of(fake.requests[1], IMAGE_PART) == 2 && count_of(fake.requests[2], IMAGE_PART) == 1 && strstr(fake.requests[2], "could not read it") && strstr(fake.requests[2], "second"));
    SEND(a, "third");
    UNTIL(ui.idle);
    CHECK(fake.seen == 5 && !count_of(fake.requests[4], IMAGE_PART) && strstr(fake.requests[4], "first") && strstr(fake.requests[4], "third"));
    char *file = xstrdup(agent_file(a));
    agent_free(a);
    CHECK((a = agent_open(file, fake.port, on_ui, NULL, err)));   /* it stays out when the chat is opened again */
    SEND(a, "fourth");
    UNTIL(ui.idle);
    CHECK(!count_of(fake.requests[5], IMAGE_PART) && count_of(fake.requests[5], "could not read it") == 2 && strstr(fake.requests[5], "still here"));
    SEND(a, "fifth");                          /* no picture left to leave out: an error like any other */
    UNTIL(ui.idle);
    CHECK(fake.seen == 7 && ui.kind == ITEM_ERROR && strstr(ui.last, "non-finite"));
    agent_free(a);
    free(file);
    CHECK(shell("rm -rf blind dot.png"));
}
static void drawings(void) {
    if (!shell("command -v uv > /dev/null")) { printf("   (not tried: uv is not installed)\n"); return; }
    use("vector-drawing");
    script("sun.svg", SVG "<rect width=\"200\" height=\"100\" fill=\"#8cf\"/><circle cx=\"50\" cy=\"50\" r=\"30\" fill=\"#fc0\"/></svg>");
    json *args = json_parse("{\"path\":\"sun.svg\"}");
    attachment seen;
    bool good;
    char *text = tool_run(mode, dir, "look", args, NULL, &good, &seen, NULL);
    CHECK(good && !strcmp(text, "viewBox 0 0 200 100, 2 shapes.") && seen.data && jpeg_wide(&seen));
    free(text);
    json_free(args);
    attach_free(&seen);
    CHECK(tool_ok("look", "{\"path\":\"sun.svg\",\"part\":\"20,20,60,60\"}", "Only the part 20,20,60,60.") && tool_ok("look", "{\"path\":\"sun.svg\",\"part\":[20,20,60,60]}", "Only the part")
          && !tool_ok("look", "{\"path\":\"sun.svg\",\"part\":\"300,0,9,9\"}", "outside the drawing") && !tool_ok("look", "{\"path\":\"sun.svg\",\"part\":\"left\"}", "x,y,width,height"));
    agent *a = begin((reply[]){{.tool = "look", .args = "{\"path\":\"sun.svg\"}"}, {.how = BLIND}, {.text = "end"}}, 3);
    CHECK(agent_set_harness(a, "vector-drawing", err));
    agent_set_options(a, &(agent_options){.vision = true});
    SEND(a, "draw");
    UNTIL(ui.idle);
    CHECK(fake.seen == 3 && count_of(fake.requests[1], IMAGE_PART) == 1 && !count_of(fake.requests[2], IMAGE_PART) && strstr(fake.requests[2], "viewBox 0 0 200 100"));
    agent_free(a);
    script("logo.svg", SVG "<circle cx=\"50\" cy=\"50\" r=\"30\" fill=\"#fff\"/><rect width=\"9\" height=\"9\" fill=\"url(#sky)\"/><use xlink:href=\"#leaf\"/></svg>");
    CHECK(tool_ok("look", "{\"path\":\"logo.svg\"}", "shown here on gray") && tool_ok("look", "{\"path\":\"logo.svg\"}", "<rect> uses \"#sky\", which does not exist") && tool_ok("look", "{\"path\":\"logo.svg\"}", "\"#leaf\""));
    script("none.svg", SVG "<g id=\"a\"/><g id=\"a\"/><script>x</script></svg>");
    CHECK(tool_ok("look", "{\"path\":\"none.svg\"}", "nothing is visible") && tool_ok("look", "{\"path\":\"none.svg\"}", "used twice") && tool_ok("look", "{\"path\":\"none.svg\"}", "not drawn, and not by every program: script"));
    script("bad.svg", SVG "\n<g></svg>");
    CHECK(!tool_ok("look", "{\"path\":\"bad.svg\"}", "line 2"));
    script("bad.svg", "<svg viewBox=\"0 0 9 9\"/>");
    CHECK(!tool_ok("look", "{\"path\":\"bad.svg\"}", "must start with <svg xmlns"));
    /* Nothing from outside: no other file, no address. */
    script("bad.svg", SVG "<image xlink:href=\"/etc/hosts\" width=\"9\" height=\"9\"/></svg>");
    CHECK(!tool_ok("look", "{\"path\":\"bad.svg\"}", "another file") && !tool_ok("look", "{\"path\":\"../sun.svg\"}", "outside the project") && !tool_ok("look", "{\"path\":\"gone.svg\"}", "no such file"));
    /* The picture of the user, and one of the project, next to the drawing. */
    attachment photo;
    char p[1200];
    CHECK(shell("printf 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==' | base64 -d > dot.png"));
    snprintf(p, sizeof p, "%s/dot.png", dir);
    CHECK(attach_load(p, NULL, 0, true, &photo, err));
    args = json_parse("{\"path\":\"sun.svg\",\"reference\":\"attached\"}");
    text = tool_run(mode, dir, "look", args, NULL, &good, &seen, &photo);
    CHECK(good && !strncmp(text, "Left: the reference. Right: your drawing.\n", 41) && seen.data);
    free(text);
    json_free(args);
    attach_free(&seen);
    attach_free(&photo);
    CHECK(tool_ok("look", "{\"path\":\"sun.svg\",\"reference\":\"dot.png\"}", "Left: the reference.") && !tool_ok("look", "{\"path\":\"sun.svg\",\"reference\":\"sun.svg\"}", "must be a picture")
          && !tool_ok("look", "{\"path\":\"sun.svg\",\"reference\":\"attached\"}", "attached no picture") && !tool_ok("look", "{\"path\":\"sun.svg\",\"reference\":\"/etc/hosts\"}", "outside the project"));
    CHECK(shell("rm -f *.svg dot.png"));
    use("code");
}
/* A page comes back as a picture, after trying it, and reaches nothing outside. */
static void pages(void) {
#ifdef __APPLE__
    bool chrome = shell("ls -d '/Applications/Google Chrome.app' /Applications/Chromium.app 2> /dev/null | grep -q .");
#else
    bool chrome = shell("command -v google-chrome chromium chromium-browser > /dev/null");
#endif
    if (!chrome || !shell("command -v uv > /dev/null")) { printf("   (not tried: Chrome or uv is not installed)\n"); return; }
    use("web-page");
    script("page.html", "<!doctype html><title>t</title><button id=\"b\" onclick=\"this.textContent = 'pressed'\">press</button><script>console.error('oh no')</script>");
    json *args = json_parse("{\"path\":\"page.html\",\"width\":390,\"try\":\"document.querySelector('#b').click(); document.querySelector('#b').textContent\"}");
    attachment seen;
    bool good;
    char *text = tool_run(mode, dir, "look", args, NULL, &good, &seen, NULL);
    CHECK(good && strstr(text, "page.html at 390 pixels.") && strstr(text, "Value of try: \"pressed\"") && strstr(text, "oh no") && seen.data);
    free(text);
    json_free(args);
    attach_free(&seen);
    script("away.html", "<!doctype html><link rel=\"stylesheet\" href=\"https://example.com/a.css\"><p>x</p>");
    CHECK(tool_ok("look", "{\"path\":\"away.html\"}", "Loaded from the network, and it must not be: https://example.com/a.css"));
    script("hosts.html", "<!doctype html><p>x</p>");
    CHECK(!tool_says("look", "{\"path\":\"hosts.html\",\"try\":\"await fetch('file:///etc/hosts').then(r => r.text()).catch(() => 'blocked')\"}", "localhost"));
    CHECK(!tool_ok("look", "{\"path\":\"../page.html\"}", "outside the project") && !tool_ok("look", "{\"path\":\"gone.html\"}", "no such file") && !tool_ok("look", "{\"path\":\"page.html\",\"width\":9}", "from 280 to 2560"));
    CHECK(shell("rm -f *.html"));
    use("code");
}
/* A script writes the documents in a sandbox, and look shows them. */
static void documents(void) {
#ifndef __APPLE__
    printf("   (not tried: the Documents harness is only for macOS)\n");
    return;
#endif
    if (!shell("ls -d '/Applications/Google Chrome.app' /Applications/Chromium.app 2> /dev/null | grep -q .") || !shell("command -v uv > /dev/null")) { printf("   (not tried: Chrome or uv is not installed)\n"); return; }
    use("documents");
    script("data.csv", "a,2\nb,3\n");
    script("all.py", "import csv\nfrom pptx import Presentation\nfrom pptx.util import Inches\nfrom docx import Document\nfrom openpyxl import Workbook\n"
        "p = Presentation(); s = p.slides.add_slide(p.slide_layouts[6]); s.shapes.add_textbox(Inches(1), Inches(1), Inches(4), Inches(1)).text_frame.text = 'Hello'\n"
        "s.shapes.add_textbox(Inches(9), Inches(1), Inches(4), Inches(1)).text_frame.text = 'Out'\np.save('deck.pptx')\n"
        "d = Document(); d.add_heading('Plan', 1); d.add_paragraph('one two three'); d.save('plan.docx')\n"
        "w = Workbook(); t = w.active\nfor r in csv.reader(open('data.csv')): t.append([r[0], int(r[1])])\nt['B3'] = '=SUM(B1:B2)'; t['C1'] = '12.50'; w.save('sums.xlsx')\nprint('done')\n");
    CHECK(tool_ok("make", "{\"path\":\"all.py\"}", "goes past the edge") && exists("deck.pptx") && exists("plan.docx") && exists("sums.xlsx"));
    CHECK(tool_ok("make", "{\"path\":\"all.py\"}", "headings: Plan") && tool_ok("make", "{\"path\":\"all.py\"}", "1 formulas") && tool_ok("make", "{\"path\":\"all.py\"}", "Figures written as text: C1"));
    CHECK(tool_ok("look", "{\"path\":\"deck.pptx\"}", "All 1 slides") && tool_ok("look", "{\"path\":\"plan.docx\"}", "Part 1 of 1") && tool_ok("look", "{\"path\":\"sums.xlsx\"}", "Sheet 1 of 1"));
    CHECK(!tool_ok("look", "{\"path\":\"deck.pptx\",\"page\":4}", "there are 1 slides") && !tool_ok("look", "{\"path\":\"sums.xlsx\",\"page\":2}", "there are 1 sheets") && !tool_ok("look", "{\"path\":\"all.py\"}", "") && !tool_ok("make", "{\"path\":\"../all.py\"}", "outside the project"));
    script("none.py", "print('hi')\n");
    CHECK(!tool_ok("make", "{\"path\":\"none.py\"}", "saved no .pptx"));
    /* What the user made or changed stays. */
    CHECK(shell("echo mine >> plan.docx") && !tool_ok("make", "{\"path\":\"all.py\"}", "changed by the user") && shell("tail -n 1 plan.docx | grep -q mine"));
    script("evil.py", "import os, socket, subprocess\nfrom docx import Document\n"
        "def t(f):\n try: f(); print('ALLOWED')\n except Exception as e: print('blocked')\n"
        "t(lambda: open('/private/tmp/ds4-gui-evil', 'w'))\nt(lambda: socket.create_connection(('127.0.0.1', 80), 1))\nt(lambda: subprocess.run(['/bin/ls']))\nt(lambda: open(os.path.expanduser('~/.CFUserTextEncoding')).read())\nDocument().save('evil.docx')\n");
    CHECK(tool_ok("make", "{\"path\":\"evil.py\"}", "blocked\nblocked\nblocked\nblocked\nSaved evil.docx"));
    CHECK(shell("rm -rf *.py *.csv *.pptx *.docx *.xlsx"));
    use("code");
}
static void modeling(void) {
#ifndef __APPLE__
    printf("   (not tried: the Blender harness is only for macOS)\n");
    return;
#endif
    /* Each session has its own goal and tools, and a new one starts afresh. */
    agent *a = begin((reply[]){{.tool = "build", .args = "{\"path\":\"cup.py\"}"}, {.text = "end"}, {.text = "ok"}}, 3);
    CHECK(agent_set_harness(a, "blender", err) && !strcmp(agent_harness(a)->id, "blender"));
    ui.idle = false;
    CHECK(agent_send(a, "a cup", NULL, 0, err));
    UNTIL(ui.idle);
    CHECK(strstr(fake.requests[0], "agent working in /") && strstr(fake.requests[0], "Here the work is 3D modeling") && strstr(fake.requests[0], "\"look\"") && !strstr(fake.requests[0], "\"build\""));
    CHECK(strstr(fake.requests[1], "unknown tool"));
    CHECK(agent_set_harness(a, "code", err));
    ui.idle = false;
    CHECK(agent_send(a, "hi", NULL, 0, err));
    UNTIL(ui.idle);
    CHECK(strstr(fake.requests[2], "agent working in /") && strstr(fake.requests[2], "\"bash\"") && !strstr(fake.requests[2], "\"look\"") && !strstr(fake.requests[2], "a cup"));
    agent_free(a);
    if (!shell("ls ~/Library/Application\\ Support/Blender/*/scripts/addons/blender_mcp_addon.py /Applications/Blender.app > /dev/null 2>&1")) { printf("   (scripts not tried: Blender or its addon is missing)\n"); return; }

    use("blender");
    script("cup.py", "b = cut(cylinder(20, 30), cylinder(18, 30, at=(0,0,2)))\nprint('hello')\n");
    CHECK(tool_ok("model", "{\"path\":\"cup.py\",\"formats\":\"stl\"}", "Size 40.0 x 40.0 x 30.0 mm") && exists("cup.stl"));
    CHECK(tool_ok("model", "{\"path\":\"cup.py\",\"formats\":\"stl\"}", "Closed solid, standing on the bed.\nThe script printed:\nhello"));
    script("bad.py", "box(1,2,3)\nboxx(1)\n");
    CHECK(!tool_ok("model", "{\"path\":\"bad.py\",\"formats\":\"stl\"}", "line 2: boxx(1)") && !exists("bad.stl"));
    CHECK(!tool_ok("look", "{\"path\":\"cup.py\",\"view\":\"inside\"}", "view must be all"));
    CHECK(!tool_ok("model", "{\"path\":\"../cup.py\",\"formats\":\"stl\"}", "outside the project") && !tool_ok("model", "{\"path\":\"cup.stl\",\"formats\":\"stl\"}", ".py script"));
    script("two.py", "box(10,10,10)\nbox(5,5,5,at=(20,0,-1))\n");
    CHECK(tool_ok("model", "{\"path\":\"two.py\",\"formats\":\"stl\"}", "there are 2 objects") && tool_ok("model", "{\"path\":\"two.py\",\"formats\":\"stl\"}", "below the bed"));
    script("more.py", "cup = lathe([(0,0),(30,0),(35,60),(33,60),(28,3),(0,3)])\njoin(cup, tube([(31.5,0,50),(50,0,48),(50,0,20),(30,0,15)], 6))\n");
    CHECK(tool_ok("model", "{\"path\":\"more.py\",\"formats\":\"stl\"}", "Closed solid, standing on the bed."));
    script("bend.py", "join(box(30,4,60), cut(tube([(0,-1,35),(0,-8,34),(0,-16,30),(0,-20,34),(0,-20,48)], 12), cylinder(4, 16, at=(0,-20,36))))\n");
    CHECK(tool_ok("model", "{\"path\":\"bend.py\",\"formats\":\"stl\"}", "Size 30.0 x 28.3 x 60.0") && !tool_says("model", "{\"path\":\"bend.py\",\"formats\":\"stl\"}", "no colors")); /* the tight bend was lost */
    /* A script cannot touch anything. */
    script("evil.py", "import os, socket, subprocess\n"
        "def t(f):\n try: f(); print('ALLOWED')\n except Exception as e: print('blocked')\n"
        "t(lambda: open(os.path.join(os.path.dirname(__file__), 'evil'), 'w'))\nt(lambda: os.remove(__file__))\n"
        "t(lambda: socket.create_connection(('127.0.0.1', 80), 1))\nt(lambda: subprocess.run(['/bin/ls']))\nt(lambda: open(os.path.expanduser('~/.CFUserTextEncoding')).read())\nbox(1,1,1)\n");
    CHECK(tool_ok("model", "{\"path\":\"evil.py\",\"formats\":\"stl\"}", "printed:\nblocked\nblocked\nblocked\nblocked\nblocked"));
    CHECK(tool_ok("execute_blender_code", "{\"code\":\"print(len(bpy.data.objects), box(1,2,3).name)\"}", "1 box.001"));
    CHECK(!tool_ok("execute_blender_code", "{\"code\":\"1/0\"}", "division by zero") && !tool_ok("look", "{\"path\":\"cup.py\",\"reference\":\"attached\"}", "attached no picture"));
    /* Every format, colors kept through join and cut, and files of the user left alone. */
    script("duck.py", "a = color(sphere(20, at=(0,0,20)), '#F7D02C')\nb = color(sphere(12, at=(0,0,44)), '#CC2010')\nd = join(a, b, box(4,4,60))\nd = cut(d, cylinder(3, 9, at=(0,0,-1)))\nd.name = 'duck'\n"
                      "print(sorted((m.name, sum(p.material_index == i for p in d.data.polygons) > 0) for i, m in enumerate(d.data.materials)))\n");
    CHECK(tool_ok("model", "{\"path\":\"duck.py\",\"formats\":\"stl, .glb,OBJ,blend\"}", "[('#B8BCC4', True), ('#CC2010', True), ('#F7D02C', True)]"));
    CHECK(tool_ok("model", "{\"path\":\"duck.py\",\"formats\":[\"glb\",\"obj\",\"blend\"]}", "\nSaved duck.blend, duck.glb, duck.obj, duck.mtl")); /* ours: replaced */
    CHECK(tool_ok("model", "{\"path\":\"duck.py\",\"formats\":\"stl\"}", "The .stl has no colors"));
    CHECK(exists("duck.stl") && shell("head -c 4 duck.glb | grep -q glTF && grep -aq '\"name\":\"duck\"' duck.glb && grep -aq '#F7D02C' duck.glb && grep -q '^mtllib duck.mtl' duck.obj && grep -q '^o duck' duck.obj"
                                       " && grep -q 'newmtl #CC2010' duck.mtl && [ $(wc -c < duck.blend) -gt 10000 ]"));
    script("open.py", "o = box(10,10,10)\nbm = bmesh.new(); bm.from_mesh(o.data); bm.faces.ensure_lookup_table(); bm.faces.remove(bm.faces[0]); bm.to_mesh(o.data); bm.free()\nbox(5,5,5,at=(20,0,-9))\n");
    CHECK(tool_ok("model", "{\"path\":\"open.py\",\"formats\":\"glb\"}", "2 objects, 22 triangles") && !tool_says("look", "{\"path\":\"open.py\"}", "To check"));
    CHECK(tool_ok("model", "{\"path\":\"open.py\",\"formats\":\"stl\"}", "not a closed solid"));
    CHECK(shell("echo mine >> duck.blend") && !tool_ok("model", "{\"path\":\"duck.py\",\"formats\":\"blend\"}", "changed by the user") && shell("tail -c 5 duck.blend | grep -q mine"));
    CHECK(shell("echo mine > cup.glb") && !tool_ok("model", "{\"path\":\"cup.py\",\"formats\":\"stl,glb\"}", "changed by the user"));
    CHECK(!tool_ok("model", "{\"path\":\"cup.py\"}", "use ask first") && !tool_ok("model", "{\"path\":\"cup.py\",\"formats\":\"fbx\"}", "formats must be"));
    script("tint.py", "color(box(1,1,1), 'yellow')\n");
    CHECK(!tool_ok("model", "{\"path\":\"tint.py\",\"formats\":\"glb\"}", "color must look like"));
    script("part.py", "D = 5\n");
    script("uses.py", "import part\nbox(part.D, 1, 1)\n");
    CHECK(tool_ok("model", "{\"path\":\"uses.py\",\"formats\":\"stl\"}", "Size 5.0 x"));
    script("part.py", "D = 57\n");
    CHECK(tool_ok("model", "{\"path\":\"uses.py\",\"formats\":\"stl\"}", "Size 57.0 x")); /* nothing old is kept */
    script("ever.py", "while True: pass\n"); /* Stop works, and so does the next call */
    atomic_bool stop = false;
    pthread_t late;
    char p[1200];
    pthread_create(&late, NULL, stop_soon, &stop);
    json *args = json_parse("{\"path\":\"ever.py\",\"formats\":\"stl\"}");
    attachment seen;
    bool good;
    char *text = tool_run(mode, dir, "model", args, &stop, &good, &seen, NULL);
    CHECK(!good && strstr(text, "stopped by the user"));
    free(text);
    json_free(args);
    pthread_join(late, NULL);
    CHECK(tool_ok("look", "{\"path\":\"cup.py\",\"view\":\"30,20\"}", "View: 30,20."));
    /* The picture of the user goes to the server, and comes back next to the model. */
    attachment photo;
    CHECK(shell("base64 -d < dot > dot.png") || shell("printf 'iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==' | base64 -d > dot.png"));
    snprintf(p, sizeof p, "%s/dot.png", dir);
    CHECK(attach_load(p, NULL, 0, true, &photo, err));
    args = json_parse("{\"path\":\"cup.py\",\"reference\":\"attached\"}");
    text = tool_run(mode, dir, "look", args, NULL, &good, &seen, &photo);
    CHECK(good && strstr(text, "Left: the reference.") && strstr(text, "View: corner.") && seen.data);
    CHECK(jpeg_wide(&seen));
    free(text);
    json_free(args);
    attach_free(&seen);
    attach_free(&photo);
    CHECK(tool_ok("look", "{\"path\":\"cup.py\",\"reference\":\"dot.png\"}", "Left: the reference.") && !tool_ok("look", "{\"path\":\"cup.py\",\"reference\":\"cup.py\"}", "must be a picture")
          && !tool_ok("look", "{\"path\":\"cup.py\",\"reference\":\"/etc/hosts\"}", "outside the project"));
    use("code");
    CHECK(!tool_ok("model", "{\"path\":\"cup.py\",\"formats\":\"stl\"}", "unknown tool"));

    /* The picture reaches the model in a user message, if it can see. */
    for (int sees = 0; sees < 2; sees++) {
        a = begin((reply[]){{.tool = "look", .args = "{\"path\":\"cup.py\"}"}, {.text = "nice"}}, 2);
        CHECK(agent_set_harness(a, "blender", err));
        agent_set_options(a, &(agent_options){.vision = sees});
        ui.idle = false;
        CHECK(agent_send(a, "look at it", NULL, 0, err));
        UNTIL(ui.idle);
        json *j = json_parse(fake.requests[1]);
        const json *m = last_message(j);
        CHECK(!strcmp(json_str(json_get(m, "role")), sees ? "user" : "tool"));
        if (sees) CHECK(!strncmp(json_str(json_get(json_get(json_first(json_get(m, "content")), "image_url"), "url")), "data:image/jpeg;base64,/9j/", 27));
        else CHECK(strstr(json_str(json_get(m, "content")), "cannot see pictures"));
        json_free(j);
        agent_free(a);
    }
}

static void watching(void) {
    live_info l = {0};
    live_app idle = {.seconds = 10, .tokens = 8192}, busy = {.busy = true, .seconds = 75};
    live_metric m[LIVE_METRICS];
    char s[256], body[600];
#define SAMPLE(rest) do { pthread_mutex_lock(&fake.lock); snprintf(body, sizeof body, "{\"pid\":%d,\"context_length\":32768," rest "}", getpid()); \
        fake.status = body; pthread_mutex_unlock(&fake.lock); live_sample(&l, fake.port); } while (0)
#define SAYS(app, tone, text) do { live_tone t_ = live_state(&l, app, s, sizeof s); \
        if (t_ != tone || strcmp(s, text)) { fprintf(stderr, "%s:%d: %d %s\n", __FILE__, __LINE__, t_, s); exit(1); } } while (0)
    live_sample(&l, 1);                        /* nobody there */
    CHECK(l.phase == LIVE_OFF);
    SAYS(&idle, TONE_OFF, "Model off");
    SAYS((&(live_app){.starting = true}), TONE_WORK, "Starting the model");
    live_sample(&l, fake.port);                /* a ds4-server without the patch */
    CHECK(l.phase == LIVE_UNKNOWN && l.memory < 0);
    SAYS(&idle, TONE_IDLE, "Model on");
    SAYS(&busy, TONE_WORK, "Working, 1:15");
    SAMPLE("\"phase\":\"idle\",\"output_tps\":15.84,\"prefill_tps\":0");
    SAYS(&idle, TONE_IDLE, "Idle");
    SAYS((&(live_app){.busy = true, .tool = "bash npm test", .seconds = 12}), TONE_WORK, "Running bash npm test, 12 s");
    SAYS((&(live_app){.busy = true, .waiting = true, .seconds = 3700}), TONE_WAIT, "Waiting for your ok, 1:01:40");
    CHECK(l.memory > 0 && l.disk < 0 && live_metrics(&l, &idle, m) >= 4);
    CHECK(!strcmp(m[0], "output 15.8 tok/s") && !strcmp(m[1], "prefill – tok/s") && !strcmp(m[l.gpu < 0 ? 2 : 3], "context 25%"));
    SAMPLE("\"phase\":\"prefill\",\"seconds\":10,\"cached_tokens\":1000,\"prompt_tokens\":13000,\"prompt_done\":4000,\"prefill_tps\":1");
    SAYS(&busy, TONE_WORK, "Reading 3,000 of 12,000 tokens, 31 s left");
    CHECK(l.speed == 300 && l.disk >= 0 && live_progress(&l) == 0.25);
    live_metrics(&l, &busy, m);
    CHECK(!strcmp(m[1], "prefill 300 tok/s"));
    SAMPLE("\"phase\":\"prefill\",\"seconds\":20,\"cached_tokens\":1000,\"prompt_tokens\":13000,\"prompt_done\":4000"); /* no news for 10 s */
    SAYS(&busy, TONE_WORK, "Reading 3,000 of 12,000 tokens, 21 s left");
    CHECK(l.speed == 300);
    SAMPLE("\"phase\":\"prefill\",\"seconds\":90,\"cached_tokens\":1000,\"prompt_tokens\":13000,\"prompt_done\":4000"); /* late */
    SAYS(&busy, TONE_WORK, "Reading 3,000 of 12,000 tokens, 1 s left");
    SAMPLE("\"phase\":\"prefill\",\"seconds\":90,\"cached_tokens\":1000,\"prompt_tokens\":13000,\"prompt_done\":10000");
    SAYS(&busy, TONE_WORK, "Reading 9,000 of 12,000 tokens, 31 s left");
    SAMPLE("\"phase\":\"prefill\",\"cached_tokens\":1000,\"prompt_tokens\":1000,\"prompt_done\":1000");
    SAYS(&busy, TONE_WORK, "Reading 0 of 0 tokens");
    CHECK(live_progress(&l) == -1);
    SAMPLE("\"phase\":\"prefill\",\"seconds\":7,\"cached_tokens\":568,\"prompt_tokens\":3504,\"prompt_done\":568,\"model\":\"/m/Nemo-95B.Q8.gguf\"");
    SAYS(&busy, TONE_WORK, "Reading 2,936 tokens, 7 s"); /* no news yet */
    CHECK(live_progress(&l) == 0);
    live_model(&l, s, sizeof s);
    CHECK(!strcmp(s, "Nemo-95B.Q8"));
    char *file = live_details(&l, &busy);
    CHECK(!strncmp(file, "Model     Nemo-95B.Q8\n", 22));
    free(file);
    SAMPLE("\"phase\":\"think\",\"seconds\":61,\"prompt_tokens\":3000,\"prompt_done\":3000,\"completion_tokens\":1002,\"recent_tps\":15.5,\"output_tps\":9");
    SAYS(&busy, TONE_WORK, "Thinking: 1,002 tokens, 1:01");
    SAYS(&idle, TONE_WORK, "Thinking: 1,002 tokens, 1:01, for another program");
    SAYS((&(live_app){.seconds = 1}), TONE_WORK, "Thinking: 1,002 tokens, 1:01"); /* just stopped */
    live_metrics(&l, &busy, m);
    CHECK(!strcmp(m[0], "output 15.5 tok/s") && !strcmp(m[l.gpu < 0 ? 2 : 3], "context 12%"));
    char *d = live_details(&l, &busy);
    CHECK(strstr(d, "3,000 tokens: 0 already in memory") && strstr(d, "4,002 of 32,768"));
    free(d);
    SAMPLE("\"phase\":\"new\"");             /* a phase from the future */
    live_model(&l, s, sizeof s);
    CHECK(l.phase == LIVE_UNKNOWN && !*s);
    char log[1100];
    setenv("DIR", dir, 1);
    CHECK(!system("cd \"$DIR\" && mkdir -p ds/gguf elsewhere && cd ds && for f in B-7B a-1B x-DSpark-support y-Vision-Encoder z-Vision s-00001-of-00009; do printf GGUFx > gguf/$f.gguf; done"
                  " && echo no > gguf/broken.gguf && printf GGUF > ../elsewhere/Outside.gguf && ln -s ../elsewhere/Outside.gguf ds4flash.gguf && ln -s gguf/B-7B.gguf double.gguf && ln -s nothing.gguf lost.gguf"
                  " && printf '#!/bin/sh\\necho \"$@\"\\n' > ds4-server && chmod +x ds4-server"));
    model_file files[8];
    snprintf(log, sizeof log, "%s/ds", dir);
    CHECK(server_models(log, files, 8) == 3 && server_models(log, files + 4, 1) == 1 && server_models("/nothing", files + 4, 4) == 0);
    CHECK(!strcmp(files[0].name, "a-1B") && !strcmp(files[1].name, "B-7B") && !strcmp(files[2].name, "Outside"));
    CHECK(!files[1].linked && files[2].linked && files[1].size == 5 && strstr(files[1].path, "/gguf/B-7B.gguf"));
    for (int k = 0; k < 2; k++) {                  /* with and without a chosen model */
        char ds[1100];
        snprintf(ds, sizeof ds, "%s", log);
        char out[1200];
        snprintf(out, sizeof out, "%s/out", ds);
        pid_t pid = server_start(NULL, ds, k ? "/m/a b.gguf" : NULL, 8000, 4096, out, err);
        CHECK(pid > 0);
        for (int i = 0; i < 500 && server_alive(pid); i++) usleep(10000);
        char *said = server_log_tail(out, 1);
        CHECK(!strcmp(said, k ? "--ssd-streaming --ctx 4096 --port 8000 -m /m/a b.gguf" : "--ssd-streaming --ctx 4096 --port 8000"));
        free(said);
    }
    snprintf(log, sizeof log, "%s/log", dir);
    FILE *f = fopen(log, "w");
    CHECK(f && fputs("one\ntwo\nthree\n", f) >= 0 && !fclose(f));
    char *one = server_log_tail(log, 1), *two = server_log_tail(log, 2), *all = server_log_tail(log, 9);
    CHECK(!strcmp(one, "three") && !strcmp(two, "two\nthree") && !strcmp(all, "one\ntwo\nthree"));
    free(one); free(two); free(all);
}

static void parsing(void) {
    const char *bad[] = {"", "{", "{\"a\":}", "[1,]", "\"\\u12\"", "\"\\x\"", "{} x", "\"open", "[1 2]", "nul"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) { json *j = json_parse(bad[i]); CHECK(!j); }
    char deep[2000];
    memset(deep, '[', sizeof deep - 1); deep[sizeof deep - 1] = 0;
    CHECK(!json_parse(deep));
    buf b = {0};
    buf_json(&b, "a\"\\\n\x01é\xff");
    CHECK(!strcmp(b.p, "\"a\\\"\\\\\\n\\u0001é\xef\xbf\xbd\""));
    buf_free(&b);
    buf_base64(&b, "hello", 5); CHECK(!strcmp(b.p, "aGVsbG8=")); buf_free(&b);
    const char *p = "# T\n- x\ntext\n```c\nint a;\n```\n| a |\n```\nopen";
    md_type want[] = {MD_HEADING, MD_BULLET, MD_TEXT, MD_CODE, MD_TABLE, MD_CODE};
    const char *text[] = {"T", "x", "text", "int a;", "| a |", "open"};
    md_block m;
    int n = 0;
    for (; md_next(&p, &m); n++) CHECK(m.type == want[n] && m.len == strlen(text[n]) && !strncmp(m.start, text[n], m.len));
    static const char *const marks[][2] = {{"a **b** *c* `d<e` & f", "a <b>b</b> <i>c</i> <tt>d&lt;e</tt> &amp; f"}, {"snake_case_name 2 * 3 * 4", "snake_case_name 2 * 3 * 4"},
        {"**open", "**open"}, {"***x*** _y_", "<b><i>x</i></b> <i>y</i>"}, {"`**`", "<tt>**</tt>"}, {"**a *b* c**", "<b>a <i>b</i> c</b>"}, {"\\*no\\*", "*no*"}, {"", ""},
        {"[t](https://a.b/?x&y)", "<a href=\"https://a.b/?x&amp;y\">t</a>"}, {"[t](file:///etc/passwd)", "[t](file:///etc/passwd)"}, {"items[i](x)", "items[i](x)"}};
    for (size_t i = 0; i < sizeof marks / sizeof *marks; i++) {
        char *out = md_markup(marks[i][0], strlen(marks[i][0]));
        if (strcmp(out, marks[i][1])) { fprintf(stderr, "%s\n%s\n", marks[i][0], out); exit(1); }
        free(out);
    }
    CHECK(n == 6);
}

static const char ask_color[] = "{\"question\":\"Color?\",\"options\":[\"Red\",\"Blue \\\"sky\\\"\",\"Green\"],\"multiple\":true}";
static void asking(void) {
    use("3d-modeling");
    buf list = {0};
    harness_tools_json(mode, &list);
    json *schema = json_parse(list.p);
    CHECK(schema && strstr(list.p, "\"ask\""));
    buf_free(&list);
    json_free(schema);
    agent *a = begin((reply[]){{.tool = "ask", .args = ask_color}, {.tool = "ask", .args = "{\"question\":\"Size?\",\"options\":[\"S\",\"Other\xe2\x80\xa6\",\"L\",\"other\"]}"}, {.tool = "ask", .args = "{\"question\":\"Why?\",\"options\":[\"x\"]}"},
                               {.tool = "ask", .args = ask_color}}, 4);
    CHECK(agent_send(a, "go", NULL, 0, err));
    UNTIL(ui.waiting && fake.seen == 1);
    CHECK(ui.options == -3);
    agent_choose(a, ui.waiting + 9, 1, NULL);  /* another card */
    agent_choose(a, ui.waiting, 5, " e oro");
    UNTIL(ui.waiting && fake.seen == 2);
    CHECK(strstr(fake.requests[1], "The user chose: \\\"Red\\\", \\\"Green\\\"\\nThe user wrote:  e oro") && ui.options == 2);
    agent_answer(a, ui.waiting, false);        /* you decide; then a question without a choice is refused, not shown */
    UNTIL(ui.waiting && fake.seen == 4);
    CHECK(strstr(fake.requests[2], "leaves the choice to you") && strstr(fake.requests[3], "ask needs a question"));
    agent_stop(a);
    UNTIL(ui.idle);
    agent_free(a);
}

static size_t count_lines(const char *file, const char *with) {
    chat_info i;
    char *s = chat_read(file, &i, err);
    size_t n = 0;
    CHECK(s);
    for (char *p = s; (p = strstr(p, with)); p++) n++;
    free(s); free(i.file); free(i.folder); free(i.title); free(i.harness);
    return n;
}
static void saving(void) {
    char where[1100], file[1200], cmd[2400];
    snprintf(where, sizeof where, "%s/support/chats", dir);
    unsigned char px[] = {1, 2, 3, 250};
    buf b = {0};
    for (size_t n = 0; n <= 4; n++) {
        buf t = {0};
        buf_base64(&t, px, n);
        CHECK(buf_unbase64(&b, buf_str(&t)) && b.len == n && !memcmp(buf_str(&b), px, n));
        buf_free(&t); buf_free(&b);
    }
    CHECK(!buf_unbase64(&b, "abc") && !buf_unbase64(&b, "a=bc"));
    buf_free(&b);
    chat_info *list;
    CHECK(!chats_list(where, &list));
    free(list);

    agent *a = begin((reply[]){{.think = "hm", .text = "I see.", .tool = "list", .args = "{\"path\":\".\"}"}, {.text = "Done \xc3\xa9.", .used = 700}}, 2);
    agent_save_in(a, where);
    CHECK(!agent_file(a));
    attachment files[2] = {{.kind = ATTACH_IMAGE, .name = xstrdup("a.jpg"), .data = memcpy(xcalloc(1, 4), px, 4), .len = 4}, {.kind = ATTACH_TEXT, .name = xstrdup("n.txt"), .data = xstrdup("note"), .len = 4}};
    CHECK(agent_send(a, "  First caf\xc3\xa9 line, a lot longer than sixty na\xc3\xafve characters in total\nsecond", files, 2, err));
    snprintf(file, sizeof file, "%s", agent_file(a));
    UNTIL(ui.idle && fake.seen == 2);
    agent_free(a);                             /* must not empty the file */
    struct stat st;
    CHECK(!stat(file, &st) && (st.st_mode & 0777) == 0600 && count_lines(file, "\n{\"m\":") == 5 && !count_lines(file, "\n{\"cut\""));
    CHECK(chats_list(where, &list) == 1 && !strncmp(list->title, "First caf\xc3\xa9 line, a", 19) && strstr(list->title, "\xe2\x80\xa6") && !strcmp(list->folder, dir));
    chats_free(list, 1);

    /* Again from disk, with a last line cut by a crash. */
    FILE *f = fopen(file, "a");
    CHECK(f && fputs("{\"m\":{\"role\":\"us", f) >= 0 && !fclose(f));
    a = begin((reply[]){{.text = "ok"}}, 1);
    agent_free(a);
    ui.items = 0;
    a = agent_open(file, fake.port, on_ui, NULL, err);
    CHECK(a && ui.items == 4 && !strcmp(ui.text, "I see.Done \xc3\xa9.") && !strcmp(ui.think, "hm") && ui.tokens == 705 && strstr(ui.output, "support/"));
    CHECK(!strcmp(agent_file(a), file) && !strcmp(agent_root(a), dir));
    CHECK(agent_send(a, "again", NULL, 0, err));
    UNTIL(ui.idle && fake.seen == 1);
    CHECK(strstr(fake.requests[0], "AQID+g==") && strstr(fake.requests[0], "Done \xc3\xa9.") && strstr(fake.requests[0], "\"tool_call_id\":\"c1\"") && !strstr(fake.requests[0], "\"us\""));
    json *whole = json_parse(fake.requests[0]);
    CHECK(whole);
    json_free(whole);
    CHECK(agent_reset(a, err) && !agent_file(a)); /* a new chat leaves the old one alone */
    agent_free(a);
    CHECK(count_lines(file, "\n{\"m\":") == 7);

    /* The app died while a tool was running. */
    char *made;
    int fd = chat_create(where, dir, "crash", "3d-modeling", &made, err);
    CHECK(fd >= 0);
    buf_puts(&b, "{\"m\":{\"role\":\"system\",\"content\":\"s\"}}\n{\"m\":{\"role\":\"user\",\"content\":\"go\"}}\n{\"m\":{\"role\":\"user\",\"content\":\"gone\"}}\n{\"cut\":2}\n"
                 "{\"m\":{\"role\":\"assistant\",\"content\":\"\",\"tool_calls\":[{\"id\":\"x1\"},{\"id\":\"x2\"}]}}\n{\"m\":{\"role\":\"tool\",\"tool_call_id\":\"x1\",\"content\":\"r\"}}");
    CHECK(chat_write(fd, &b));
    close(fd);
    a = begin((reply[]){{.text = "ok"}}, 1);
    agent_free(a);
    a = agent_open(made, fake.port, on_ui, NULL, err);
    CHECK(a && !strcmp(agent_harness(a)->id, "3d-modeling") && agent_send(a, "go", NULL, 0, err));
    UNTIL(ui.idle && fake.seen == 1);
    CHECK(strstr(fake.requests[0], "\"x2\",\"content\":\"error: interrupted") && !strstr(fake.requests[0], "gone"));
    agent_free(a);
    CHECK(count_lines(made, "x1\",\"content") == 1 && count_lines(made, "x2\",\"content") == 1);
    free(made);

    /* Damaged files are skipped; an unusable folder does not stop the work. */
    snprintf(cmd, sizeof cmd, "echo what > %s/bad.jsonl; : > %s/empty.jsonl; mkdir %s/dir.jsonl", where, where, where);
    CHECK(!system(cmd) && chats_list(where, &list) == 2);
    chats_free(list, 2);
    snprintf(cmd, sizeof cmd, "%s/bad.jsonl", where);
    CHECK(!agent_open(cmd, fake.port, on_ui, NULL, err) && strstr(err, "damaged"));
    a = begin((reply[]){{.text = "ok"}}, 1);
    agent_save_in(a, cmd);
    CHECK(agent_send(a, "go", NULL, 0, err));
    UNTIL(ui.idle && fake.seen == 1);
    CHECK(!agent_file(a) && strstr(ui.last, "cannot be saved") && !strcmp(ui.text, "ok"));
    agent_free(a);
}

int main(void) {
    char tmp[] = "/tmp/ds4-gui-test.XXXXXX";
    CHECK(mkdtemp(tmp) && realpath(tmp, dir));
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t len = sizeof a;
    fake.fd = socket(AF_INET, SOCK_STREAM, 0);
    CHECK(!bind(fake.fd, (struct sockaddr *)&a, sizeof a) && !listen(fake.fd, 8) && !getsockname(fake.fd, (struct sockaddr *)&a, &len));
    fake.port = ntohs(a.sin_port);
    char own[1100];
    snprintf(own, sizeof own, "%s/own/harnesses", dir);
    harness_dirs("harnesses", own);
    use("code");
    pthread_t t;
    pthread_create(&t, NULL, serve, NULL);
#define RUN(f) do { f(); puts("ok " #f); } while (0)
    RUN(parsing); RUN(watching); RUN(tools); RUN(harnesses); RUN(solids); RUN(drawings); RUN(pages); RUN(documents); RUN(modeling); RUN(approvals); RUN(auto_edit); RUN(stopping); RUN(thinking); RUN(loops); RUN(context); RUN(failures); RUN(blind); RUN(asking); RUN(saving); RUN(files);
    harness_free(mode);
    char cmd[1100];
    snprintf(cmd, sizeof cmd, "rm -r %s", dir);
    return system(cmd) != 0;
}
