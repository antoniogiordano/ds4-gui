/* Runs one task with the real core of the app and no window: same harness, same
 * tools, same server. Allows what the app would ask about only with --allow, and
 * answers questions with a text given before. One line of JSON for each event.
 *   run PORT HARNESSES HARNESS FOLDER SECONDS THINK ANSWER PROMPT [--allow] */
#include "../core/agent.h"
#include "../core/chats.h"
#include "../core/server.h"
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static int waiting; static bool question, busy, started;
static long long begin;

static void event(void *ctx, const agent_event *e) {
    (void)ctx;
    buf b = {0};
    pthread_mutex_lock(&lock);
    double t = (double)(now_ms() - begin) / 1000;
    if (e->type == EV_STATUS) {
        busy = e->busy;
        if (busy) started = true;
        buf_printf(&b, "{\"t\":%.1f,\"busy\":%s,\"tokens\":%d}", t, busy ? "true" : "false", e->tokens);
    } else if (e->type == EV_APPEND) {
        buf_printf(&b, "{\"t\":%.1f,\"id\":%d,\"field\":\"%s\",\"text\":", t, e->id, e->field == FIELD_TEXT ? "text" : e->field == FIELD_REASONING ? "think" : "draft");
        buf_json(&b, e->text ? e->text : "");
        buf_puts(&b, "}");
    } else if (e->type == EV_ITEM && e->kind == ITEM_TOOL) {
        static const char *const names[] = {"drafting", "waiting", "running", "ok", "failed", "denied"};
        if (e->status == TOOL_WAITING) { waiting = e->id; question = e->option_count > 0; }
        if (e->status != TOOL_DRAFTING) {
            buf_printf(&b, "{\"t\":%.1f,\"id\":%d,\"tool\":", t, e->id);
            buf_json(&b, e->name ? e->name : "");
            buf_printf(&b, ",\"status\":\"%s\",\"title\":", names[e->status]);
            buf_json(&b, e->title ? e->title : "");
            if (e->output) { buf_puts(&b, ",\"output\":"); buf_json(&b, e->output); }
            buf_puts(&b, "}");
        }
    } else if (e->type == EV_ITEM && (e->kind == ITEM_NOTE || e->kind == ITEM_ERROR)) {
        buf_printf(&b, "{\"t\":%.1f,\"%s\":", t, e->kind == ITEM_NOTE ? "note" : "error");
        buf_json(&b, e->text ? e->text : "");
        buf_puts(&b, "}");
    }
    if (b.len) { puts(b.p); fflush(stdout); }
    buf_free(&b);
    pthread_cond_broadcast(&cond);
    pthread_mutex_unlock(&lock);
}

int main(int argc, char **argv) {
    char err[ERR_MAX] = "";
    if (argc < 9) return 2;
    int port = atoi(argv[1]), limit = atoi(argv[5]), think = atoi(argv[6]);
    bool allow = argc > 9 && !strcmp(argv[9], "--allow"), stopped = false;
    model_info m;
    if (!server_probe(port, &m)) { fprintf(stderr, "no server\n"); return 2; }
    harness_dirs(argv[2], "/nonexistent");
    begin = now_ms();
    agent *a = agent_new(argv[4], port, event, NULL, err);
    if (!a || !agent_set_harness(a, argv[3], err) || agent_harness(a)->problem) { fprintf(stderr, "%s\n", err); return 2; }
    agent_set_options(a, &(agent_options){.think = (think_level)think, .opening = "", .vision = m.vision, .can_inject = m.inject, .context = m.context, .auto_edit = true});
    if (!agent_send(a, argv[8], NULL, 0, err)) { fprintf(stderr, "%s\n", err); return 2; }
    for (;;) {
        pthread_mutex_lock(&lock);
        struct timespec until;
        clock_gettime(CLOCK_REALTIME, &until);
        until.tv_sec += 1;
        if (!waiting) pthread_cond_timedwait(&cond, &lock, &until);
        int id = waiting;
        bool q = question, done = started && !busy;
        waiting = 0;
        pthread_mutex_unlock(&lock);
        if (id && q) agent_choose(a, id, 0, argv[7]);
        else if (id) agent_answer(a, id, allow);
        if (done) break;
        if (!stopped && now_ms() - begin > limit * 1000LL) { stopped = true; puts("{\"timeout\":true}"); agent_stop(a); }
    }
    agent_free(a);
    return 0;
}
