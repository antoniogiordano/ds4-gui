/* The window for Linux, and nothing else: it draws agent events and forwards
 * clicks. Everything the app decides or does is in core. ui/main.m is the same
 * window for the Mac. */
#include "ui.h"
#include <glib-unix.h>
#include <glib/gstdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "../../core/chats.h"
#include "../../core/live.h"
#include "../../core/server.h"

#define APP_ID "io.github.antoniogiordano.ds4gui"
#define ACTION(name) static void name(GSimpleAction *action, GVariant *value, gpointer data)
#define NO_ARGS (void)action, (void)value, (void)data

/* One open chat: its agent and what it shows. Events still in flight keep it. */
typedef struct {
    int refs;
    agent *agent;                              /* NULL once closed */
    GtkWidget *log, *tail, *doing;             /* the star, at the end of the log */
    GHashTable *rows;
    bool busy;
    int tokens;
} chat;

static struct {
    GtkApplication *gtk;
    GtkWidget *window, *title, *subtitle, *side, *side_box, *scroll, *holder, *start, *harness_button, *harness_list, *welcome, *veil;
    GtkWidget *error, *folder, *files_row, *input, *hint, *send, *levels[3], *level_note, *opening, *opening_title, *opening_note, *auto_edit;
    GtkWidget *bar, *spin, *dot, *state, *read, *metrics, *details, *details_box, *more;
    GMenu *models;
    GKeyFile *settings;
    char *settings_file, *chats, *shipped, *program, *log_file;
    GThreadPool *bg, *io, *watch;              /* one thread each: what is sent to it goes in order */
    int port, context;
    chat *now, *working;                       /* on screen; using the model, maybe the same */
    GHashTable *news, *known;                  /* chats that finished unseen; the name and icon of each harness */
    GPtrArray *pending;                        /* attachments waiting to be sent */
    GPtrArray *later;                          /* files opened before the model answered */
    model_info model;
    bool stick, sampling, sampled;
    char *problem, *doing;
    double since;
    int skipped;
    guint falling;                             /* about to scroll to the end */
    live_info live;
    /* only for bg */
    pid_t server;
    bool tried;
    /* only for watch */
    live_info sample;
} A;

static void refresh(void);
static void refresh_bar(void);
static void read_list(void);
static void poll_server(void);
static bool open_folder(const char *path);
static void select_harness(void);

/* ---- Settings ---- */

static char *get(const char *key) { return g_key_file_get_string(A.settings, "ds4-gui", key, NULL); }
static int get_int(const char *key, int def) {
    GError *e = NULL;
    int v = g_key_file_get_integer(A.settings, "ds4-gui", key, &e);
    if (e) { g_error_free(e); return def; }
    return v;
}
static void put(const char *key, const char *value) {
    char *was = get(key);
    if (g_strcmp0(was, value)) {
        if (value) g_key_file_set_string(A.settings, "ds4-gui", key, value);
        else g_key_file_remove_key(A.settings, "ds4-gui", key, NULL);
        g_key_file_save_to_file(A.settings, A.settings_file, NULL);
    }
    g_free(was);
}
static void put_int(const char *key, int v) { char s[16]; g_snprintf(s, sizeof s, "%d", v); put(key, s); }

/* ---- Small things ---- */

static double seconds(void) { return (double)g_get_monotonic_time() / 1e6; }
static void fail(const char *s) { gtk_label_set_text(GTK_LABEL(A.error), s ? s : ""); gtk_widget_set_visible(A.error, s && *s); }
static void set_text(GtkWidget *label, const char *s) { if (strcmp(gtk_label_get_text(GTK_LABEL(label)), s)) gtk_label_set_text(GTK_LABEL(label), s); }
static const char *chat_file(const chat *c) { return c && c->agent ? agent_file(c->agent) : NULL; }
static bool same(const char *a, const char *b) { return a && b && !strcmp(a, b); }

typedef struct { void (*fn)(void *); void *data; } job;
static void run_job(gpointer data, gpointer none) { job j = *(job *)data; (void)none; g_free(data); j.fn(j.data); }
static void send_to(GThreadPool *pool, void (*fn)(void *), void *data) {
    job *j = g_new(job, 1);
    *j = (job){fn, data};
    g_thread_pool_push(pool, j, NULL);
}

/* ---- Chats ---- */

static void chat_unref(chat *c) {
    if (!g_atomic_int_dec_and_test(&c->refs)) return;
    g_hash_table_destroy(c->rows);
    g_object_unref(c->log);
    g_free(c);
}
static gboolean on_main(gpointer data);
static void on_event(void *ctx, const agent_event *e) {
    chat *c = ctx;
    g_atomic_int_inc(&c->refs);
    g_idle_add(on_main, ui_event_copy(e, c));
}
static chat *chat_new(void) {
    chat *c = g_new0(chat, 1);
    c->refs = 1;
    c->rows = g_hash_table_new_full(NULL, NULL, NULL, (GDestroyNotify)row_free);
    c->doing = ui_line("", "dim small");
    c->tail = ui_box(GTK_ORIENTATION_HORIZONTAL, 8, ui_star(), c->doing, NULL);
    gtk_widget_set_visible(c->tail, FALSE);
    c->log = ui_box(GTK_ORIENTATION_VERTICAL, 14, c->tail, NULL);
    gtk_widget_set_margin_top(c->log, 18);
    gtk_widget_set_margin_bottom(c->log, 14);
    g_object_ref_sink(c->log);
    return c;
}
static void chat_close(chat *c) {
    if (!c) return;
    if (c->agent) agent_free(c->agent);        /* no events after this */
    c->agent = NULL;
    chat_unref(c);
}
static void chat_clear(chat *c) {
    for (GtkWidget *w = gtk_widget_get_first_child(c->log), *next; w; w = next) {
        next = gtk_widget_get_next_sibling(w);
        if (w != c->tail) gtk_box_remove(GTK_BOX(c->log), w);
    }
    g_hash_table_remove_all(c->rows);
}
static void show_chat(chat *c) {
    if (A.now && A.now != c) {
        gtk_box_remove(GTK_BOX(A.holder), A.now->log);
        if (A.now != A.working) chat_close(A.now); /* it is on disk */
    }
    A.now = c;
    if (chat_file(c)) g_hash_table_remove(A.news, chat_file(c));
    gtk_box_append(GTK_BOX(A.holder), c->log);
    const char *folder = agent_root(c->agent);
    char *name = g_path_get_basename(folder);
    put("folder", folder);
    gtk_window_set_title(GTK_WINDOW(A.window), name);
    set_text(A.title, name);
    set_text(A.folder, folder);
    g_free(name);
    select_harness();
    gtk_widget_set_visible(A.start, !chat_file(c) && !g_hash_table_size(c->rows));
    A.stick = true;
    fail(NULL);
    read_list();
    refresh();
}
static char *chosen_harness(void) {
    char *id = get("harness");
    if (id && g_hash_table_contains(A.known, id)) return id;
    g_free(id);
    return g_strdup("code");
}
/* A new chat there. One that is working goes on in the background. */
static bool open_folder(const char *path) {
    char err[ERR_MAX] = "";
    chat *c = chat_new();
    if (!(c->agent = agent_new(path, A.port, on_event, c, err))) { chat_close(c); fail(err); return false; }
    agent_save_in(c->agent, A.chats);
    char *id = chosen_harness();
    agent_set_harness(c->agent, id, err);
    g_free(id);
    show_chat(c);
    return true;
}
static void open_chat(const char *file) {
    char err[ERR_MAX] = "";
    if (same(file, chat_file(A.now))) return;
    if (same(file, chat_file(A.working))) { show_chat(A.working); return; }
    chat *c = chat_new();
    if (!(c->agent = agent_open(file, A.port, on_event, c, err))) { chat_close(c); read_list(); fail(err); return; }
    show_chat(c);
}
static void settle(gpointer key, gpointer value, gpointer data) { row *r = value; (void)key; (void)data; if (r->settle) r->settle(r); }
static void handle(chat *c, const ui_event *e) {
    row *r = g_hash_table_lookup(c->rows, GINT_TO_POINTER(e->number));
    if (!c->agent) return;                     /* closed meanwhile */
    if (e->type == EV_STATUS) {
        bool ended = c->busy && !e->busy;
        c->busy = e->busy;
        c->tokens = e->tokens;
        if (ended) {
            if (c == A.working) A.working = NULL;
            if (c != A.now) {
                if (chat_file(c)) g_hash_table_add(A.news, g_strdup(chat_file(c)));
                chat_close(c);
            }
            read_list();
        }
    } else if (e->type == EV_RESET) {
        c->tokens = 0;
        chat_clear(c);
        if (c == A.now) { gtk_widget_set_visible(A.start, TRUE); A.stick = true; fail(NULL); }
    } else if (e->type == EV_APPEND) {
        if (r && r->append) r->append(r, e->text ? e->text : "", e->field);
        return;
    } else {
        if (!r) {
            g_hash_table_foreach(c->rows, settle, NULL);
            r = row_new(e, &c->agent);
            g_hash_table_insert(c->rows, GINT_TO_POINTER(e->number), r);
            if (c == A.now) gtk_widget_set_visible(A.start, FALSE);
            gtk_box_insert_child_after(GTK_BOX(c->log), r->view, gtk_widget_get_prev_sibling(c->tail));
        }
        if (r->update) r->update(r, e);
    }
    refresh();
}
static gboolean on_main(gpointer data) {
    ui_event *e = data;
    chat *c = e->chat;
    handle(c, e);
    ui_event_free(e);
    chat_unref(c);
    return G_SOURCE_REMOVE;
}

/* ---- List of chats ---- */

static void any_row(gpointer key, gpointer value, gpointer data) {
    row *r = value;
    bool *waits = data;
    (void)key;
    if (r->waiting) waits[0] = true;
    if (r->asking) waits[1] = true;
}
static void on_new_there(GtkButton *b, gpointer data) { (void)b; open_folder(data); }
static void on_trash(GtkButton *b, gpointer data) {
    GtkWidget *line = data;
    char *file = g_strdup(g_object_get_data(G_OBJECT(line), "file")), *folder = g_strdup(g_object_get_data(G_OBJECT(line), "folder"));
    GtkWidget *pop = gtk_widget_get_ancestor(GTK_WIDGET(b), GTK_TYPE_POPOVER);
    GError *e = NULL;
    GFile *f = g_file_new_for_path(file);
    gtk_popover_popdown(GTK_POPOVER(pop));
    if (same(file, chat_file(A.working))) fail("This chat is working: stop it first.");
    else if (!g_file_trash(f, NULL, &e)) { fail(e->message); g_error_free(e); }
    else if (!same(file, chat_file(A.now)) || !open_folder(folder)) read_list();
    g_object_unref(f);
    g_free(file);
    g_free(folder);
}
static void on_menu(GtkGestureClick *g, int n, double x, double y, gpointer line) {
    GtkWidget *pop = gtk_popover_new(), *b = ui_button("Move Chat to Trash", G_CALLBACK(on_trash), line);
    (void)g; (void)n;
    gtk_button_set_has_frame(GTK_BUTTON(b), FALSE);
    gtk_popover_set_child(GTK_POPOVER(pop), b);
    gtk_widget_set_parent(pop, line);
    gtk_popover_set_pointing_to(GTK_POPOVER(pop), &(GdkRectangle){(int)x, (int)y, 1, 1});
    g_signal_connect_swapped(line, "destroy", G_CALLBACK(gtk_widget_unparent), pop);
    gtk_popover_popup(GTK_POPOVER(pop));
}
static GtkWidget *folder_line(const char *folder) {
    char *name = g_path_get_basename(folder), *about = g_strdup_printf("New chat in %s", folder);
    GtkWidget *l = ui_line(name, "dim small strong"), *add = ui_icon_button("list-add-symbolic", about, NULL, NULL);
    g_signal_connect_data(add, "clicked", G_CALLBACK(on_new_there), g_strdup(folder), (GClosureNotify)(void (*)(void))g_free, 0);
    gtk_widget_set_hexpand(l, TRUE);
    GtkWidget *row = gtk_list_box_row_new();
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), ui_box(GTK_ORIENTATION_HORIZONTAL, 6, gtk_image_new_from_icon_name("folder-symbolic"), l, add, NULL));
    gtk_list_box_row_set_activatable(GTK_LIST_BOX_ROW(row), FALSE);
    gtk_list_box_row_set_selectable(GTK_LIST_BOX_ROW(row), FALSE);
    gtk_widget_set_tooltip_text(row, folder);
    g_free(name);
    g_free(about);
    return row;
}
static GtkWidget *chat_line(const chat_info *c) {
    char **known = g_hash_table_lookup(A.known, c->harness ? c->harness : "");
    GtkWidget *l = ui_line(c->title, NULL), *row = gtk_list_box_row_new();
    GtkWidget *in = ui_box(GTK_ORIENTATION_HORIZONTAL, 6, gtk_image_new_from_icon_name(known ? ui_icon(known[1]) : "dialog-question-symbolic"), l, NULL);
    bool works = same(c->file, chat_file(A.working)), waits[2] = {false, false};
    gtk_widget_set_hexpand(l, TRUE);
    if (works) g_hash_table_foreach(A.working->rows, any_row, waits);
    if (works || g_hash_table_contains(A.news, c->file)) {
        bool wait = waits[0] || waits[1];
        GtkWidget *dot = ui_line("●", wait ? "wait small" : works ? "good small" : "accent small");
        gtk_widget_set_tooltip_text(dot, wait ? "Waiting for you" : works ? "Working" : "Finished");
        gtk_box_append(GTK_BOX(in), dot);
    }
    GDateTime *when = g_date_time_new_from_unix_local((gint64)c->when);
    char *date = when ? g_date_time_format(when, "%x %H:%M") : g_strdup(""), *tip = g_strdup_printf("%s\n%s", c->title, date);
    gtk_widget_set_tooltip_text(row, tip);
    if (when) g_date_time_unref(when);
    g_free(date);
    g_free(tip);
    gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), in);
    g_object_set_data_full(G_OBJECT(row), "file", g_strdup(c->file), g_free);
    g_object_set_data_full(G_OBJECT(row), "folder", g_strdup(c->folder), g_free);
    GtkGesture *right = gtk_gesture_click_new();
    gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(right), GDK_BUTTON_SECONDARY);
    g_signal_connect(right, "pressed", G_CALLBACK(on_menu), row);
    gtk_widget_add_controller(row, GTK_EVENT_CONTROLLER(right));
    return row;
}
static void read_list(void) {
    chat_info *all = NULL;
    size_t n = chats_list(A.chats, &all);
    ui_clear(A.side);
    for (size_t i = 0; i < n; i++) {
        if (!i || strcmp(all[i].folder, all[i - 1].folder)) gtk_list_box_append(GTK_LIST_BOX(A.side), folder_line(all[i].folder));
        GtkWidget *row = chat_line(&all[i]);
        gtk_list_box_append(GTK_LIST_BOX(A.side), row);
        if (same(all[i].file, chat_file(A.now))) gtk_list_box_select_row(GTK_LIST_BOX(A.side), GTK_LIST_BOX_ROW(row));
    }
    chats_free(all, n);
}
static void on_chat_picked(GtkListBox *box, GtkListBoxRow *row, gpointer data) {
    char *file = g_strdup(g_object_get_data(G_OBJECT(row), "file"));
    (void)box; (void)data;
    if (file) open_chat(file);
    g_free(file);
}

/* ---- Model server ---- */

static char *server_folder(void) {
    char *beside = g_path_get_dirname(A.program), *up = g_path_get_dirname(beside), *up2 = g_path_get_dirname(up), *found = NULL;
    char *all[] = {g_strdup(g_getenv("DS4_DIR")), get("ds4"), g_build_filename(up2, "ds4", NULL), g_build_filename(up, "ds4", NULL), g_build_filename(g_get_home_dir(), "ds4", NULL)};
    for (size_t i = 0; i < G_N_ELEMENTS(all); i++) {
        if (!found && all[i] && *all[i] && server_dir_valid(all[i])) found = all[i];
        else g_free(all[i]);
    }
    g_free(beside); g_free(up); g_free(up2);
    return found;
}
/* The one chosen in the menu, or NULL for the default of ds4. */
static char *model_path(void) {
    char *p = get("model");
    if (p && *p && !g_access(p, R_OK)) return p;
    g_free(p);
    return NULL;
}
typedef struct { char *folder, *model, *problem; bool starting, stop; model_info m; } poll_job; /* the settings are read before leaving the main thread */
static gboolean polled(gpointer data) {
    poll_job *p = data;
    A.model = p->m;
    if (p->m.online && A.later) {
        GPtrArray *files = A.later;
        A.later = NULL;
        for (guint i = 0; i < files->len; i++) {
            GFile *f = g_file_new_for_path(files->pdata[i]);
            g_application_open(G_APPLICATION(A.gtk), &f, 1, "");
            g_object_unref(f);
        }
        g_ptr_array_unref(files);
    }
    if (p->problem || p->m.online || p->starting) { g_free(A.problem); A.problem = p->m.online ? NULL : g_strdup(p->problem); }
    g_free(p->folder); g_free(p->model); g_free(p->problem); g_free(p);
    refresh();
    return G_SOURCE_REMOVE;
}
static void poll_work(void *data) {
    poll_job *p = data;
    if (p->stop) { server_stop(A.server); A.server = 0; A.tried = false; }
    if (!server_probe(A.port, &p->m)) {
        if (A.server && !server_alive(A.server)) {
            char *last = server_log_tail(A.log_file, 1);
            p->problem = g_strdup_printf("ds4-server quit: %s", last ? last : "");
            free(last);
            A.server = 0;
        } else if (!A.server && !A.tried) {
            char err[ERR_MAX] = "", *own = g_build_filename(A.program, "ds4-server", NULL);
            A.tried = true;
            if (!p->folder) p->problem = g_strdup("ds4 not found: choose its folder in the menu.");
            else if (!(A.server = server_start(g_access(own, X_OK) ? NULL : own, p->folder, p->model, A.port, A.context, A.log_file, err))) p->problem = g_strdup(err);
            g_free(own);
        }
    }
    p->starting = A.server != 0;
    g_idle_add(polled, p);
}
static poll_job *poll_new(void) {
    poll_job *p = g_new0(poll_job, 1);
    p->folder = server_folder();
    p->model = model_path();
    return p;
}
static void poll_server(void) { if (!A.working) send_to(A.bg, poll_work, poll_new()); }
static gboolean on_poll(gpointer data) { (void)data; poll_server(); return G_SOURCE_CONTINUE; }
static void allow_start(void *data) { (void)data; if (!A.server) A.tried = false; }
ACTION(on_start_server) {
    NO_ARGS;
    send_to(A.bg, allow_start, NULL);
    g_clear_pointer(&A.problem, g_free);
    poll_server();
    refresh();
}
typedef struct { char *path; bool linked, foreign; } model_job;
static gboolean model_chosen(gpointer data) {
    model_job *j = data;
    if (j->foreign) fail("Another program started this ds4-server: quit it there, then choose the model.");
    else {
        put("model", j->linked ? NULL : j->path); /* the default follows ds4flash.gguf, which download_model.sh moves */
        poll_job *p = poll_new();
        p->stop = true;
        A.model = (model_info){0};
        g_clear_pointer(&A.problem, g_free);
        send_to(A.bg, poll_work, p);
    }
    refresh();
    g_free(j->path);
    g_free(j);
    return G_SOURCE_REMOVE;
}
static void model_work(void *data) { model_job *j = data; model_info m; j->foreign = !A.server && server_probe(A.port, &m); g_idle_add(model_chosen, j); }
/* The conversation stays: the new model reads it again with the next message. value: "1/path" for the default, or "0/path". */
ACTION(on_model) {
    (void)action; (void)data;
    const char *v = g_variant_get_string(value, NULL);
    if (A.working) { fail("The agent is working: press Stop before changing model."); return; }
    if (A.model.online && same(A.live.model, v + 1)) { put("model", *v == '1' ? NULL : v + 1); return; }
    model_job *j = g_new0(model_job, 1);
    j->path = g_strdup(v + 1);
    j->linked = *v == '1';
    send_to(A.bg, model_work, j);
}
/* Lists the models each time the menu opens. */
static void fill_models(GtkMenuButton *b, gpointer data) {
    char *dir = server_folder(), *chosen = model_path(), *on = NULL;
    model_file *files = g_new0(model_file, 64);
    int n = dir ? server_models(dir, files, 64) : 0;
    (void)b; (void)data;
    g_menu_remove_all(A.models);
    for (int i = 0; i < n; i++) {
        char *size = g_strdup_printf("%s  (%.1f GB)", files[i].name, files[i].size / 1e9), *id = g_strdup_printf("%d%s", files[i].linked, files[i].path);
        GMenuItem *item = g_menu_item_new(size, NULL);
        g_menu_item_set_action_and_target(item, "app.model", "s", id);
        g_menu_append_item(A.models, item);
        g_object_unref(item);
        if (A.model.online && *A.live.model ? !strcmp(A.live.model, files[i].path) : chosen ? !strcmp(chosen, files[i].path) : files[i].linked) { g_free(on); on = g_strdup(id); }
        g_free(size);
        g_free(id);
    }
    if (!n) g_menu_append(A.models, dir ? "No models in the gguf folder of ds4" : "ds4 folder not found", "app.none");
    g_simple_action_set_state(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(A.gtk), "model")), g_variant_new_string(on ? on : ""));
    g_free(on); g_free(chosen); g_free(dir); g_free(files);
}
static void ds4_picked(GObject *source, GAsyncResult *res, gpointer data) {
    GFile *f = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(source), res, NULL);
    char *path = f ? g_file_get_path(f) : NULL;
    (void)data;
    if (path && !server_dir_valid(path)) fail("That is not the ds4 folder: it has no ds4_server.c.");
    else if (path) { put("ds4", path); on_start_server(NULL, NULL, NULL); }
    g_free(path);
    g_clear_object(&f);
}
static void folder_dialog(const char *title, GAsyncReadyCallback done) {
    GtkFileDialog *d = gtk_file_dialog_new();
    gtk_file_dialog_set_title(d, title);
    gtk_file_dialog_select_folder(d, GTK_WINDOW(A.window), NULL, done, NULL);
    g_object_unref(d);
}
ACTION(on_ds4) { NO_ARGS; folder_dialog("Choose the ds4 folder, the one with download_model.sh in it", ds4_picked); }

/* ---- Harness ---- */

static void free_known(gpointer p) { g_strfreev(p); }
static void take_harness(const char *id) {
    char err[ERR_MAX] = "";
    if (A.now && !agent_set_harness(A.now->agent, id, err)) { select_harness(); fail(err); return; }
    const harness *h = A.now ? agent_harness(A.now->agent) : NULL;
    select_harness();
    fail(h ? h->problem : NULL);
    refresh();
}
static void read_harnesses(void) {
    harness_entry *all;
    size_t n = harness_list(&all);
    g_hash_table_remove_all(A.known);
    ui_clear(A.harness_list);
    for (size_t i = 0; i < n; i++) {
        GtkWidget *row = gtk_list_box_row_new();
        GtkWidget *in = ui_box(GTK_ORIENTATION_HORIZONTAL, 8, gtk_image_new_from_icon_name(all[i].problem ? "dialog-warning-symbolic" : ui_icon(all[i].icon)), ui_line(all[i].name, NULL), NULL);
        gtk_widget_set_margin_start(in, all[i].depth * 18);
        gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), in);
        gtk_widget_set_tooltip_text(row, all[i].problem);
        gtk_widget_set_sensitive(row, !all[i].problem);
        g_object_set_data_full(G_OBJECT(row), "id", g_strdup(all[i].id), g_free);
        gtk_list_box_append(GTK_LIST_BOX(A.harness_list), row);
        char **about = g_new0(char *, 3);
        about[0] = g_strdup(all[i].name);
        about[1] = g_strdup(all[i].icon ? all[i].icon : "");
        g_hash_table_insert(A.known, g_strdup(all[i].id), about);
    }
    harness_list_free(all, n);
    select_harness();
}
static void select_harness(void) {
    char *id = A.now ? g_strdup(agent_harness(A.now->agent)->id) : chosen_harness(), **known = g_hash_table_lookup(A.known, id);
    gtk_menu_button_set_label(GTK_MENU_BUTTON(A.harness_button), known ? known[0] : id);
    for (GtkWidget *w = gtk_widget_get_first_child(A.harness_list); w; w = gtk_widget_get_next_sibling(w))
        if (same(g_object_get_data(G_OBJECT(w), "id"), id)) gtk_list_box_select_row(GTK_LIST_BOX(A.harness_list), GTK_LIST_BOX_ROW(w));
    g_free(id);
}
/* Only before the first message: the conversation belongs to its harness. */
static void on_harness_picked(GtkListBox *box, GtkListBoxRow *row, gpointer data) {
    const char *id = g_object_get_data(G_OBJECT(row), "id");
    (void)box; (void)data;
    gtk_menu_button_popdown(GTK_MENU_BUTTON(A.harness_button));
    put("harness", id);
    take_harness(id);
}
static void harnesses_changed(void) {
    read_harnesses();
    if (A.now && !chat_file(A.now) && !g_hash_table_size(A.now->rows)) {
        char *id = g_strdup(agent_harness(A.now->agent)->id);
        if (!g_hash_table_contains(A.known, id)) { g_free(id); id = chosen_harness(); }
        take_harness(id);
        g_free(id);
    }
    read_list();
}
ACTION(on_harnesses) {
    NO_ARGS;
    gtk_menu_button_popdown(GTK_MENU_BUTTON(A.harness_button));
    harnesses_show(GTK_WINDOW(A.window), A.now ? agent_root(A.now->agent) : g_get_home_dir(), A.shipped, harnesses_changed);
}

/* ---- Sending ---- */

typedef struct { attachment file; GdkTexture *image; } pending;
static void pending_free(gpointer p) { pending *f = p; attach_free(&f->file); g_clear_object(&f->image); g_free(f); }
static void show_files(void);
static void on_drop_file(GtkButton *b, gpointer data) { (void)b; g_ptr_array_remove(A.pending, data); show_files(); refresh(); }
static void show_files(void) {
    ui_clear(A.files_row);
    for (guint i = 0; i < A.pending->len; i++) {
        pending *p = A.pending->pdata[i];
        char *about = g_strdup_printf("Remove %s", p->file.name);
        GtkWidget *x = ui_icon_button("window-close-symbolic", about, G_CALLBACK(on_drop_file), p);
        gtk_widget_set_valign(x, GTK_ALIGN_START);
        gtk_box_append(GTK_BOX(A.files_row), ui_box(GTK_ORIENTATION_HORIZONTAL, 2, ui_picture(p->file.name, p->image), x, NULL));
        g_free(about);
    }
    gtk_widget_set_visible(A.files_row, A.pending->len > 0);
}
typedef struct { char *path; GBytes *data; bool vision; pending *p; char err[ERR_MAX]; } load_job;
static gboolean loaded(gpointer data) {
    load_job *j = data;
    if (*j->err) fail(j->err);
    else if (A.pending->len >= ATTACH_MAX) { char s[64]; g_snprintf(s, sizeof s, "At most %d attachments per message", ATTACH_MAX); fail(s); }
    else { g_ptr_array_add(A.pending, j->p); j->p = NULL; show_files(); refresh(); }
    if (j->p) pending_free(j->p);
    if (j->data) g_bytes_unref(j->data);
    g_free(j->path);
    g_free(j);
    return G_SOURCE_REMOVE;
}
static void load_work(void *data) {
    load_job *j = data;
    gsize n = 0;
    const void *bytes = j->data ? g_bytes_get_data(j->data, &n) : NULL;
    j->p = g_new0(pending, 1);
    if (!attach_load(j->path, bytes, n, j->vision, &j->p->file, j->err)) { if (!*j->err) g_strlcpy(j->err, "not readable", sizeof j->err); }
    else j->p->image = ui_texture(&j->p->file, 72);
    g_idle_add(loaded, j);
}
static void load(const char *path, GBytes *data) {
    if (!A.model.online) { fail("Wait until the model is ready before attaching files."); return; }
    load_job *j = g_new0(load_job, 1);
    *j = (load_job){.path = g_strdup(path), .data = data ? g_bytes_ref(data) : NULL, .vision = A.model.vision};
    send_to(A.io, load_work, j);
}
static void load_list(GSList *files) {
    fail(NULL);
    for (; files; files = files->next) {
        char *path = g_file_get_path(files->data);
        if (path) load(path, NULL);
        g_free(path);
    }
}
static void load_texture(GdkTexture *t) {
    GBytes *png = gdk_texture_save_to_png_bytes(t);
    fail(NULL);
    load("image", png);
    g_bytes_unref(png);
}
static void files_picked(GObject *source, GAsyncResult *res, gpointer data) {
    GListModel *all = gtk_file_dialog_open_multiple_finish(GTK_FILE_DIALOG(source), res, NULL);
    (void)data;
    for (guint i = 0; all && i < g_list_model_get_n_items(all); i++) {
        GFile *f = g_list_model_get_item(all, i);
        load_list(&(GSList){f, NULL});
        g_object_unref(f);
    }
    g_clear_object(&all);
}
ACTION(on_attach) {
    NO_ARGS;
    GtkFileDialog *d = gtk_file_dialog_new();
    gtk_file_dialog_open_multiple(d, GTK_WINDOW(A.window), NULL, files_picked, NULL);
    g_object_unref(d);
}
static think_level level(void) { return (think_level)CLAMP(get_int("think", THINK_HIGH), THINK_OFF, THINK_HIGH); }
static think_level used(void) { think_level own = A.now ? agent_harness(A.now->agent)->think : THINK_UNSET; return own == THINK_UNSET ? level() : own; } /* the harness comes first */
static char *opening(void) { char *s = A.model.inject ? get("opening") : NULL; return s ? s : g_strdup(""); }
static void apply_options(void) {
    char *text = opening();
    agent_options o = {.think = level(), .opening = text, .can_inject = A.model.inject, .vision = A.model.vision, .context = A.model.context, .auto_edit = get_int("auto_edit", 1)};
    if (A.now) agent_set_options(A.now->agent, &o);
    if (A.working && A.working != A.now) agent_set_options(A.working->agent, &o);
    g_free(text);
}
static void send_message(void) {
    if (!A.now || A.now->busy || !gtk_widget_get_sensitive(A.send)) return;
    attachment files[ATTACH_MAX];
    size_t n = A.pending->len;
    char err[ERR_MAX] = "", *text = ui_text(A.input);
    for (size_t i = 0; i < n; i++) files[i] = ((pending *)A.pending->pdata[i])->file;
    apply_options();
    bool ok = agent_send(A.now->agent, text, files, n, err);
    g_free(text);
    if (!ok) { fail(err); return; }
    for (size_t i = 0; i < n; i++) ((pending *)A.pending->pdata[i])->file = (attachment){0}; /* the agent owns them now */
    g_ptr_array_set_size(A.pending, 0);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(A.input)), "", 0);
    A.now->busy = true;
    A.working = A.now;
    A.stick = true;
    show_files();
    fail(NULL);
    read_list();
    refresh();
}
static void on_send(GtkButton *b, gpointer data) { (void)b; (void)data; if (A.now && A.now->busy) agent_stop(A.now->agent); else send_message(); }
ACTION(on_stop) { NO_ARGS; if (A.working) agent_stop(A.working->agent); }
static gboolean on_key(GtkEventControllerKey *k, guint key, guint code, GdkModifierType mods, gpointer data) {
    (void)code; (void)data;
    if ((key != GDK_KEY_Return && key != GDK_KEY_KP_Enter) || mods & GDK_SHIFT_MASK) return FALSE;
    if (gtk_text_view_im_context_filter_keypress(GTK_TEXT_VIEW(A.input), gtk_event_controller_get_current_event(GTK_EVENT_CONTROLLER(k)))) return TRUE; /* it chose a word */
    send_message();
    return TRUE;
}
static void files_pasted(GObject *clip, GAsyncResult *res, gpointer data) {
    const GValue *v = gdk_clipboard_read_value_finish(GDK_CLIPBOARD(clip), res, NULL);
    (void)data;
    if (v && G_VALUE_HOLDS(v, GDK_TYPE_FILE_LIST)) {
        GSList *all = gdk_file_list_get_files(g_value_get_boxed(v));
        load_list(all);
        g_slist_free(all);
    }
}
static void image_pasted(GObject *clip, GAsyncResult *res, gpointer data) {
    GdkTexture *t = gdk_clipboard_read_texture_finish(GDK_CLIPBOARD(clip), res, NULL);
    (void)data;
    if (t) load_texture(t);
    g_clear_object(&t);
}
static void on_paste(GtkTextView *v, gpointer data) {
    GdkClipboard *clip = gtk_widget_get_clipboard(GTK_WIDGET(v));
    GdkContentFormats *f = gdk_clipboard_get_formats(clip);
    (void)data;
    if (gdk_content_formats_contain_mime_type(f, "text/uri-list") || gdk_content_formats_contain_gtype(f, GDK_TYPE_FILE_LIST)) gdk_clipboard_read_value_async(clip, GDK_TYPE_FILE_LIST, G_PRIORITY_DEFAULT, NULL, files_pasted, NULL);
    else if (!gdk_content_formats_contain_gtype(f, G_TYPE_STRING) && !gdk_content_formats_contain_mime_type(f, "text/plain") && !gdk_content_formats_contain_mime_type(f, "text/plain;charset=utf-8")) gdk_clipboard_read_texture_async(clip, NULL, image_pasted, NULL);
    else return;                               /* text goes in the box */
    g_signal_stop_emission_by_name(v, "paste-clipboard");
}
static gboolean on_drop(GtkDropTarget *t, const GValue *v, double x, double y, gpointer data) {
    (void)t; (void)x; (void)y; (void)data;
    gtk_widget_set_visible(A.veil, FALSE);
    if (G_VALUE_HOLDS(v, GDK_TYPE_FILE_LIST)) {
        GSList *all = gdk_file_list_get_files(g_value_get_boxed(v));
        load_list(all);
        g_slist_free(all);
    } else if (G_VALUE_HOLDS(v, GDK_TYPE_TEXTURE)) load_texture(g_value_get_object(v));
    else return FALSE;
    return TRUE;
}
static GdkDragAction on_drag(GtkDropTarget *t, double x, double y, gpointer data) { (void)t; (void)x; (void)y; (void)data; gtk_widget_set_visible(A.veil, TRUE); return GDK_ACTION_COPY; }
static void on_drag_out(GtkDropTarget *t, gpointer data) { (void)t; (void)data; gtk_widget_set_visible(A.veil, FALSE); }

/* ---- What is going on ---- */

static gboolean sampled(gpointer data) {
    live_info *l = data;
    bool other = strcmp(l->model, A.live.model) != 0;
    A.live = *l;
    g_free(l);
    A.sampling = false;
    A.sampled = A.live.phase != LIVE_OFF;
    if (other) refresh();
    refresh_bar();
    return G_SOURCE_REMOVE;
}
static void sample_work(void *data) { (void)data; live_sample(&A.sample, A.port); g_idle_add(sampled, g_memdup2(&A.sample, sizeof A.sample)); }
/* Twice a second while something moves, every two seconds when idle, never while the window is minimized, once the model has answered. */
static gboolean on_sample(gpointer data) {
    (void)data;
    refresh_bar();
    GdkSurface *s = gtk_native_get_surface(GTK_NATIVE(A.window));
    bool hidden = s && GDK_IS_TOPLEVEL(s) && gdk_toplevel_get_state(GDK_TOPLEVEL(s)) & (GDK_TOPLEVEL_STATE_MINIMIZED | GDK_TOPLEVEL_STATE_SUSPENDED);
    if (A.sampling || (A.sampled && hidden) || (!A.working && A.live.phase <= LIVE_IDLE && ++A.skipped < 4)) return G_SOURCE_CONTINUE;
    A.skipped = 0;
    A.sampling = true;
    send_to(A.watch, sample_work, NULL);
    return G_SOURCE_CONTINUE;
}
static void running_row(gpointer key, gpointer value, gpointer data) { row *r = value; (void)key; if (r->running) *(const char **)data = r->running; }
static int text_width(GtkWidget *label, const char *s) {
    PangoLayout *l = gtk_widget_create_pango_layout(label, s);
    int w;
    pango_layout_get_pixel_size(l, &w, NULL);
    g_object_unref(l);
    return w;
}
static void refresh_bar(void) {
    bool waits[2] = {false, false};
    const char *running = NULL;
    if (!A.bar) return;
    if (A.working) { g_hash_table_foreach(A.working->rows, any_row, waits); g_hash_table_foreach(A.working->rows, running_row, &running); }
    char *doing = g_strdup_printf("%d %d %d %s", A.working != NULL, waits[0], waits[1], running ? running : "");
    bool news = g_strcmp0(doing, A.doing) != 0;
    g_free(A.doing);
    A.doing = doing;
    if (news) { A.since = seconds(); read_list(); }
    live_app a = {.busy = A.working != NULL, .waiting = waits[0], .asking = waits[1], .starting = !A.model.online && !A.problem, .tool = running, .seconds = seconds() - A.since,
        .tokens = A.working ? A.working->tokens : A.now ? A.now->tokens : 0};
    char text[256];
    live_tone tone = live_state(&A.live, &a, text, sizeof text);
    set_text(A.state, text);
    if (A.now) {
        gtk_widget_set_visible(A.now->tail, A.now->busy && !waits[0] && !waits[1]);
        set_text(A.now->doing, text);
    }
    gtk_widget_set_css_classes(A.dot, (const char *[]){tone == TONE_WAIT ? "wait" : tone == TONE_IDLE ? "good" : "dim", "small", NULL});
    gtk_widget_set_visible(A.dot, tone != TONE_WORK);
    gtk_widget_set_visible(A.spin, tone == TONE_WORK);
    gtk_spinner_set_spinning(GTK_SPINNER(A.spin), tone == TONE_WORK);
    double part = live_progress(&A.live);
    gtk_widget_set_visible(A.read, part >= 0);
    if (part == 0) gtk_progress_bar_pulse(GTK_PROGRESS_BAR(A.read)); /* no news from the engine yet: it moves, without a measure */
    else if (part > 0) gtk_progress_bar_set_fraction(GTK_PROGRESS_BAR(A.read), part);

    /* As many numbers as fit beside the state, the most useful first. */
    live_metric m[LIVE_METRICS];
    int n = live_metrics(&A.live, &a, m), room = gtk_widget_get_width(A.bar) - text_width(A.state, text) - (part < 0 ? 110 : 200);
    GString *shown = g_string_new(NULL);
    for (int i = 0; i < n; i++) {
        gsize was = shown->len;
        g_string_append_printf(shown, "%s%s", i ? "   " : "", m[i]);
        if (text_width(A.metrics, shown->str) > room) { g_string_truncate(shown, was); break; }
    }
    set_text(A.metrics, shown->str);
    g_string_free(shown, TRUE);

    if (gtk_widget_get_visible(A.details_box)) {
        char *d = live_details(&A.live, &a), *log = A.live.phase > LIVE_OFF ? server_log_tail(A.log_file, 5) : NULL;
        char *all = g_strstrip(g_strdup_printf("%s%s%s", d, log && *log ? "\nLast lines of ds4-server\n" : "", log ? log : ""));
        set_text(A.details, all);
        g_free(all);
        free(d);
        free(log);
    }
}
ACTION(on_details) {
    NO_ARGS;
    bool show = !gtk_widget_get_visible(A.details_box);
    gtk_widget_set_visible(A.details_box, show);
    gtk_button_set_icon_name(GTK_BUTTON(A.more), show ? "pan-down-symbolic" : "pan-up-symbolic");
    put_int("details", show);
    refresh_bar();
}
static void enable(const char *action, bool on) { g_simple_action_set_enabled(G_SIMPLE_ACTION(g_action_map_lookup_action(G_ACTION_MAP(A.gtk), action)), on); }
static void refresh(void) {
    static const char *const levels[] = {"off", "low", "high"};
    char file[256], *open = opening();
    const harness *h = A.now ? agent_harness(A.now->agent) : NULL;
    live_model(&A.live, file, sizeof file);
    GString *s = g_string_new(NULL);
    if (A.problem) g_string_assign(s, A.problem);
    else if (A.model.online || A.working) {
        if (h) g_string_append_printf(s, "%s  ·  ", h->name);
        g_string_append_printf(s, "%s  ·  %s", *file ? file : *A.model.name ? A.model.name : "Model ready", A.model.vision ? "sees images" : "text only"); /* the family, when the file is unknown */
        g_string_append_printf(s, "  ·  reasoning %s%s", levels[used()], *open ? " with opening" : "");
    } else g_string_assign(s, "Starting the model…");
    set_text(A.subtitle, s->str);
    gtk_widget_set_tooltip_text(A.subtitle, s->str);
    g_string_free(s, TRUE);
    set_text(A.welcome, h && h->welcome ? h->welcome : "");

    char *note = h && h->think != THINK_UNSET ? g_strdup_printf("Not used in this chat: %s always has it %s. To change that: Harnesses… in the menu.", h->name, levels[h->think])
        : g_strdup("For the harnesses that do not choose their own. Applies from the next message. Changing it during a chat makes the model read the whole conversation again, once.");
    bool can = A.model.inject || !A.model.online;
    set_text(A.level_note, note);
    g_free(note);
    set_text(A.opening_title, used() == THINK_OFF ? "Opening of the reply" : "Opening of the reasoning");
    set_text(A.opening_note, can ? "The model goes on from this text as if it had written it. Applies to the first reply to each message, not after tools. Empty: the model decides."
        : "The running ds4-server cannot do this. Quit it and reopen ds4-gui, which starts its own.");
    gtk_widget_set_sensitive(A.opening, can);

    char *text = ui_text(A.input);
    bool busy = A.now && A.now->busy, elsewhere = A.working && A.working != A.now;
    set_text(A.hint, elsewhere ? "Another chat is working: one at a time" : "Return to send, Shift+Return for a new line");
    gtk_button_set_label(GTK_BUTTON(A.send), busy ? "Stop" : "Send");
    gtk_widget_remove_css_class(A.send, busy ? "suggested-action" : "destructive-action");
    gtk_widget_add_css_class(A.send, busy ? "destructive-action" : "suggested-action");
    gtk_widget_set_sensitive(A.send, busy || (A.now && !elsewhere && A.model.online && (!ui_blank(text) || A.pending->len)));
    enable("stop", A.working != NULL);
    enable("new", A.now && g_hash_table_size(A.now->rows));
    enable("start-server", !A.model.online && !A.working);
    enable("model", !A.working);
    g_free(text);
    g_free(open);
    refresh_bar();
}

/* ---- Settings, in their popover ---- */

static void on_level(GtkToggleButton *b, gpointer data) {
    if (!gtk_toggle_button_get_active(b)) return;
    put_int("think", GPOINTER_TO_INT(data));
    refresh();
}
static void on_auto_edit(GtkCheckButton *b, gpointer data) { (void)data; put_int("auto_edit", gtk_check_button_get_active(b)); apply_options(); }
static void on_opening(GtkTextBuffer *b, gpointer data) { char *s = ui_text(A.opening); (void)b; (void)data; put("opening", s); g_free(s); refresh(); }
static GtkWidget *text_box(GtkWidget **view, int height) {
    GtkWidget *s = gtk_scrolled_window_new();
    *view = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(*view), GTK_WRAP_WORD_CHAR);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(s), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(s), height);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(s), *view);
    return s;
}
static GtkWidget *note_label(const char *s) { GtkWidget *l = ui_label(s, "dim small"); gtk_label_set_max_width_chars(GTK_LABEL(l), 56); gtk_label_set_selectable(GTK_LABEL(l), FALSE); return l; }
static GtkWidget *build_settings(void) {
    static const char *const names[] = {"Off", "Low", "High"};
    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0), *box = text_box(&A.opening, 96), *pop = gtk_popover_new();
    gtk_widget_add_css_class(row, "linked");
    for (int i = 0; i < 3; i++) {
        A.levels[i] = gtk_toggle_button_new_with_label(names[i]);
        if (i) gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(A.levels[i]), GTK_TOGGLE_BUTTON(A.levels[0]));
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(A.levels[i]), i == (int)level());
        g_signal_connect(A.levels[i], "toggled", G_CALLBACK(on_level), GINT_TO_POINTER(i));
        gtk_box_append(GTK_BOX(row), A.levels[i]);
    }
    gtk_scrolled_window_set_has_frame(GTK_SCROLLED_WINDOW(box), TRUE);
    char *was = get("opening");
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(A.opening)), was ? was : "", -1);
    g_free(was);
    g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(A.opening)), "changed", G_CALLBACK(on_opening), NULL);
    A.auto_edit = gtk_check_button_new_with_label("Change project files without asking");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(A.auto_edit), get_int("auto_edit", 1));
    g_signal_connect(A.auto_edit, "toggled", G_CALLBACK(on_auto_edit), NULL);
    A.level_note = note_label("");
    A.opening_title = ui_line("", "strong");
    A.opening_note = note_label("");
    gtk_widget_set_margin_top(A.opening_title, 12);
    gtk_widget_set_margin_top(A.auto_edit, 12);
    GtkWidget *all = ui_box(GTK_ORIENTATION_VERTICAL, 8, ui_line("Reasoning", "strong"), row, A.level_note, A.opening_title, box, A.opening_note, A.auto_edit,
        note_label("Applies at once, only inside the project folder. Bash commands and files in .git always ask."), NULL);
    gtk_widget_add_css_class(all, "page");
    gtk_popover_set_child(GTK_POPOVER(pop), all);
    return pop;
}

/* ---- Window ---- */

static void folder_picked(GObject *source, GAsyncResult *res, gpointer data) {
    GFile *f = gtk_file_dialog_select_folder_finish(GTK_FILE_DIALOG(source), res, NULL);
    char *path = f ? g_file_get_path(f) : NULL;
    (void)data;
    if (path) open_folder(path);
    g_free(path);
    g_clear_object(&f);
}
ACTION(on_open_folder) { NO_ARGS; folder_dialog("Choose the project folder", folder_picked); }
ACTION(on_new) { NO_ARGS; if (A.now) { char *f = g_strdup(agent_root(A.now->agent)); open_folder(f); g_free(f); } }
ACTION(on_side) { NO_ARGS; gtk_widget_set_visible(A.side_box, !gtk_widget_get_visible(A.side_box)); }
ACTION(on_quit) { NO_ARGS; g_application_quit(G_APPLICATION(A.gtk)); }
static void on_typed(GtkTextBuffer *b, gpointer data) { (void)b; (void)data; refresh(); }
static gboolean to_end(gpointer data) {
    GtkAdjustment *a = data;
    A.falling = 0;
    gtk_adjustment_set_value(a, gtk_adjustment_get_upper(a) - gtk_adjustment_get_page_size(a));
    return G_SOURCE_REMOVE;
}
/* Not at once: it is placing its content now, with the old position. */
static void on_grown(GtkAdjustment *a, gpointer data) { (void)data; if (A.stick && !A.falling) A.falling = g_idle_add_full(G_PRIORITY_HIGH_IDLE, to_end, a, NULL); }
static void on_scrolled(GtkAdjustment *a, gpointer data) { (void)data; if (!A.falling) A.stick = gtk_adjustment_get_value(a) + gtk_adjustment_get_page_size(a) >= gtk_adjustment_get_upper(a) - 40; }
static void on_height(GObject *w, GParamSpec *p, gpointer data) {
    int h;
    (void)p;
    gtk_window_get_default_size(GTK_WINDOW(w), NULL, &h);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(data), MAX(120, h / 3)); /* grows with its text, up to a third of the window */
}

static const char style[] =
    ".dim { opacity: .65; } .small { font-size: 88%; } .strong { font-weight: bold; } .bad { color: @error_color; opacity: 1; } .good { color: @success_color; }"
    ".wait { color: #ff9500; } .accent { color: @theme_selected_bg_color; opacity: 1; } .code { font-family: monospace; font-size: 92%; }"
    ".card { border: 1px solid alpha(currentColor, .16); border-radius: 9px; padding: 9px 12px; background: alpha(@theme_base_color, .6); }"
    ".card.waiting { border-color: @theme_selected_bg_color; } .codebox { border-radius: 6px; background: alpha(currentColor, .06); } .codebox label { padding: 7px; } .codebox scrollbar slider { min-height: 12px; }"
    ".codebox.old { background: alpha(#ff3b30, .14); } .codebox.new { background: alpha(#34c759, .16); }"
    ".composer textview, .composer textview text { background: transparent; } .page { padding: 10px; } .bar { padding: 3px 12px; font-feature-settings: \"tnum\"; }"
    ".details { padding: 9px 14px; } .veil { background: alpha(@theme_bg_color, .9); border: 2px solid @theme_selected_bg_color; border-radius: 9px; font-size: 150%; margin: 10px; }";

static GtkWidget *build_bar(void) {
    A.spin = gtk_spinner_new();
    A.dot = ui_line("●", "dim small");
    A.state = ui_line("", "small");
    A.read = gtk_progress_bar_new();
    gtk_widget_set_size_request(A.read, 80, -1);
    gtk_widget_set_valign(A.read, GTK_ALIGN_CENTER);
    A.metrics = ui_line("", "dim small");
    gtk_widget_set_hexpand(A.metrics, TRUE);
    gtk_widget_set_halign(A.metrics, GTK_ALIGN_END);
    A.more = ui_icon_button("pan-up-symbolic", "Engine Details", NULL, NULL);
    gtk_actionable_set_action_name(GTK_ACTIONABLE(A.more), "app.details");
    GtkWidget *line = ui_box(GTK_ORIENTATION_HORIZONTAL, 8, A.spin, A.dot, A.state, A.read, A.metrics, A.more, NULL);
    gtk_widget_add_css_class(line, "bar");
    A.details = ui_label("", "code dim details");
    A.details_box = ui_box(GTK_ORIENTATION_VERTICAL, 0, A.details, NULL);
    gtk_widget_set_visible(A.details_box, FALSE);
    A.bar = line;
    return ui_box(GTK_ORIENTATION_VERTICAL, 0, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), A.details_box, line, NULL);
}
static GtkWidget *build_menu(void) {
    GMenu *all = g_menu_new(), *chat = g_menu_new(), *model = g_menu_new(), *view = g_menu_new();
    A.models = g_menu_new();
    g_menu_append(chat, "Open Project…", "app.open");
    g_menu_append(chat, "New Chat", "app.new");
    g_menu_append(chat, "Attach Files…", "app.attach");
    g_menu_append(chat, "Stop", "app.stop");
    g_menu_append(chat, "Harnesses…", "app.harnesses");
    g_menu_append_submenu(model, "Model", G_MENU_MODEL(A.models));
    g_menu_append(model, "Start ds4-server", "app.start-server");
    g_menu_append(model, "ds4 Folder…", "app.ds4");
    g_menu_append(view, "Show or Hide Chats", "app.side");
    g_menu_append(view, "Engine Details", "app.details");
    g_menu_append(view, "Quit", "app.quit");
    g_menu_append_section(all, NULL, G_MENU_MODEL(chat));
    g_menu_append_section(all, NULL, G_MENU_MODEL(model));
    g_menu_append_section(all, NULL, G_MENU_MODEL(view));
    GtkWidget *b = gtk_menu_button_new(), *pop = gtk_popover_menu_new_from_model(G_MENU_MODEL(all));
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(b), "open-menu-symbolic");
    gtk_menu_button_set_primary(GTK_MENU_BUTTON(b), TRUE);
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(b), pop);
    gtk_widget_set_tooltip_text(b, "Menu");
    g_signal_connect(pop, "map", G_CALLBACK(fill_models), NULL);
    g_object_unref(all); g_object_unref(chat); g_object_unref(model); g_object_unref(view);
    return b;
}
static GtkWidget *action_button(const char *icon, const char *about, const char *action) {
    GtkWidget *b = ui_icon_button(icon, about, NULL, NULL);
    gtk_actionable_set_action_name(GTK_ACTIONABLE(b), action);
    return b;
}
static void build_window(void) {
    GtkCssProvider *look = gtk_css_provider_new();
    G_GNUC_BEGIN_IGNORE_DEPRECATIONS
    gtk_css_provider_load_from_data(look, style, -1);
    G_GNUC_END_IGNORE_DEPRECATIONS
    gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(look), GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(look);
    g_object_set(gtk_settings_get_default(), "gtk-label-select-on-focus", FALSE, NULL);

    A.window = gtk_application_window_new(A.gtk);
    gtk_window_set_default_size(GTK_WINDOW(A.window), 1080, 720);
    gtk_window_set_title(GTK_WINDOW(A.window), "ds4-gui");
    gtk_window_set_icon_name(GTK_WINDOW(A.window), APP_ID);

    GtkWidget *head = gtk_header_bar_new(), *set = gtk_menu_button_new();
    A.title = ui_line("ds4-gui", "strong");
    A.subtitle = ui_line("", "dim small");
    gtk_label_set_xalign(GTK_LABEL(A.title), 0.5f);
    gtk_label_set_xalign(GTK_LABEL(A.subtitle), 0.5f);
    GtkWidget *titles = ui_box(GTK_ORIENTATION_VERTICAL, 0, A.title, A.subtitle, NULL);
    gtk_widget_set_valign(titles, GTK_ALIGN_CENTER);
    gtk_header_bar_set_title_widget(GTK_HEADER_BAR(head), titles);
    gtk_header_bar_pack_start(GTK_HEADER_BAR(head), action_button("sidebar-show-symbolic", "Show or Hide Chats", "app.side"));
    gtk_header_bar_pack_start(GTK_HEADER_BAR(head), action_button("document-new-symbolic", "New Chat", "app.new"));
    gtk_header_bar_pack_start(GTK_HEADER_BAR(head), action_button("folder-open-symbolic", "Open Project", "app.open"));
    gtk_header_bar_pack_end(GTK_HEADER_BAR(head), build_menu());
    gtk_menu_button_set_icon_name(GTK_MENU_BUTTON(set), "preferences-system-symbolic");
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(set), build_settings());
    gtk_widget_set_tooltip_text(set, "Settings");
    gtk_header_bar_pack_end(GTK_HEADER_BAR(head), set);
    gtk_window_set_titlebar(GTK_WINDOW(A.window), head);

    /* Chats */
    A.side = gtk_list_box_new();
    gtk_widget_add_css_class(A.side, "navigation-sidebar");
    g_signal_connect(A.side, "row-activated", G_CALLBACK(on_chat_picked), NULL);
    A.side_box = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(A.side_box), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(A.side_box), A.side);
    gtk_widget_set_size_request(A.side_box, 180, -1);

    /* Transcript */
    A.holder = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    A.scroll = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(A.scroll), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(A.scroll), ui_clamp(A.holder));
    GtkWidget *port = gtk_scrolled_window_get_child(GTK_SCROLLED_WINDOW(A.scroll));
    gtk_viewport_set_scroll_to_focus(GTK_VIEWPORT(port), FALSE);
    gtk_scrollable_set_vscroll_policy(GTK_SCROLLABLE(port), GTK_SCROLL_NATURAL); /* or a command to approve would be squeezed */
    GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(A.scroll));
    g_signal_connect(v, "changed", G_CALLBACK(on_grown), NULL);
    g_signal_connect(v, "value-changed", G_CALLBACK(on_scrolled), NULL);

    /* Empty screen */
    A.harness_list = gtk_list_box_new();
    g_signal_connect(A.harness_list, "row-activated", G_CALLBACK(on_harness_picked), NULL);
    GtkWidget *edit = gtk_button_new_with_label("Edit Harnesses…"), *pop = gtk_popover_new();
    gtk_button_set_has_frame(GTK_BUTTON(edit), FALSE);
    gtk_actionable_set_action_name(GTK_ACTIONABLE(edit), "app.harnesses");
    gtk_popover_set_child(GTK_POPOVER(pop), ui_box(GTK_ORIENTATION_VERTICAL, 6, A.harness_list, gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), edit, NULL));
    A.harness_button = gtk_menu_button_new();
    gtk_menu_button_set_popover(GTK_MENU_BUTTON(A.harness_button), pop);
    gtk_widget_set_halign(A.harness_button, GTK_ALIGN_CENTER);
    gtk_widget_set_tooltip_text(A.harness_button, "Harness");
    A.welcome = ui_label("", "dim");
    gtk_label_set_justify(GTK_LABEL(A.welcome), GTK_JUSTIFY_CENTER);
    gtk_label_set_xalign(GTK_LABEL(A.welcome), 0.5f);
    gtk_label_set_max_width_chars(GTK_LABEL(A.welcome), 60);
    A.start = ui_box(GTK_ORIENTATION_VERTICAL, 16, A.harness_button, A.welcome, NULL);
    gtk_widget_set_halign(A.start, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(A.start, GTK_ALIGN_CENTER);
    GtkWidget *over = gtk_overlay_new();
    gtk_overlay_set_child(GTK_OVERLAY(over), A.scroll);
    gtk_overlay_add_overlay(GTK_OVERLAY(over), A.start);
    gtk_widget_set_vexpand(over, TRUE);

    /* Message box */
    GtkWidget *box = text_box(&A.input, 56), *attach = action_button("mail-attachment-symbolic", "Attach Files", "app.attach");
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(box), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(box), 240);
    gtk_accessible_update_property(GTK_ACCESSIBLE(A.input), GTK_ACCESSIBLE_PROPERTY_LABEL, "Message", -1);
    g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(A.input)), "changed", G_CALLBACK(on_typed), NULL);
    g_signal_connect(A.input, "paste-clipboard", G_CALLBACK(on_paste), NULL);
    g_signal_connect(A.window, "notify::default-height", G_CALLBACK(on_height), box);
    GtkEventController *keys = gtk_event_controller_key_new();
    gtk_event_controller_set_propagation_phase(keys, GTK_PHASE_CAPTURE);
    g_signal_connect(keys, "key-pressed", G_CALLBACK(on_key), NULL);
    gtk_widget_add_controller(A.input, keys);
    A.files_row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_widget_set_visible(A.files_row, FALSE);
    A.hint = ui_line("", "dim small");
    gtk_widget_set_hexpand(A.hint, TRUE);
    A.send = ui_button("Send", G_CALLBACK(on_send), NULL);
    GtkWidget *inside = ui_box(GTK_ORIENTATION_VERTICAL, 8, A.files_row, box, ui_box(GTK_ORIENTATION_HORIZONTAL, 8, attach, A.hint, A.send, NULL), NULL);
    gtk_widget_add_css_class(inside, "card");
    gtk_widget_add_css_class(inside, "composer");
    A.error = ui_label("", "bad small");
    gtk_widget_set_visible(A.error, FALSE);
    A.folder = ui_label("", "dim small");
    gtk_label_set_wrap_mode(GTK_LABEL(A.folder), PANGO_WRAP_CHAR);
    GtkWidget *bottom = ui_clamp(ui_box(GTK_ORIENTATION_VERTICAL, 7, A.error, A.folder, inside, NULL));
    gtk_widget_set_margin_top(bottom, 8);
    gtk_widget_set_margin_bottom(bottom, 12);

    GtkWidget *right = ui_box(GTK_ORIENTATION_VERTICAL, 0, over, bottom, build_bar(), NULL), *panes = gtk_paned_new(GTK_ORIENTATION_HORIZONTAL), *all = gtk_overlay_new();
    gtk_widget_set_size_request(right, 380, -1);
    gtk_paned_set_start_child(GTK_PANED(panes), A.side_box);
    gtk_paned_set_end_child(GTK_PANED(panes), right);
    gtk_paned_set_resize_start_child(GTK_PANED(panes), FALSE);
    gtk_paned_set_shrink_start_child(GTK_PANED(panes), FALSE);
    gtk_paned_set_shrink_end_child(GTK_PANED(panes), FALSE);
    gtk_paned_set_position(GTK_PANED(panes), 240);
    A.veil = gtk_label_new("Drop to attach");
    gtk_widget_add_css_class(A.veil, "veil");
    gtk_widget_set_can_target(A.veil, FALSE);
    gtk_widget_set_visible(A.veil, FALSE);
    gtk_overlay_set_child(GTK_OVERLAY(all), panes);
    gtk_overlay_add_overlay(GTK_OVERLAY(all), A.veil);
    gtk_window_set_child(GTK_WINDOW(A.window), all);

    GtkDropTarget *drop = gtk_drop_target_new(G_TYPE_INVALID, GDK_ACTION_COPY);
    gtk_drop_target_set_gtypes(drop, (GType[]){GDK_TYPE_FILE_LIST, GDK_TYPE_TEXTURE}, 2);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(drop), GTK_PHASE_CAPTURE); /* before the message box, which would type the path */
    g_signal_connect(drop, "drop", G_CALLBACK(on_drop), NULL);
    g_signal_connect(drop, "enter", G_CALLBACK(on_drag), NULL);
    g_signal_connect(drop, "leave", G_CALLBACK(on_drag_out), NULL);
    gtk_widget_add_controller(all, GTK_EVENT_CONTROLLER(drop));

    read_harnesses();
    if (get_int("details", 0)) on_details(NULL, NULL, NULL);
    read_list();
    refresh();
    gtk_window_present(GTK_WINDOW(A.window));
    gtk_widget_grab_focus(A.input);
}

/* ---- Application ---- */

static void warm_up(void *data) { (void)data; tool_path(); }
static int env_int(const char *name, int def) { const char *s = g_getenv(name); int v = s ? atoi(s) : 0; return v > 0 ? v : def; }
/* Where the program is, with ds4-server and harnesses beside it. */
static char *own_folder(void) {
    char *exe = g_file_read_link("/proc/self/exe", NULL), *dir = exe ? g_path_get_dirname(exe) : g_strdup(".");
    g_free(exe);
    return dir;
}
static void prepare(const char *program, const char *shipped) {
    char *data = g_build_filename(g_get_user_data_dir(), "ds4-gui", NULL), *config = g_build_filename(g_get_user_config_dir(), "ds4-gui", NULL);
    char *state = g_build_filename(g_get_user_state_dir(), "ds4-gui", NULL), *mine = g_build_filename(data, "harnesses", NULL);
    g_mkdir_with_parents(data, 0700);
    g_mkdir_with_parents(config, 0700);
    g_mkdir_with_parents(state, 0700);
    A.program = g_strdup(program);
    A.shipped = g_strdup(shipped);
    A.chats = g_build_filename(data, "chats", NULL);
    A.log_file = g_build_filename(state, "ds4-server.log", NULL);
    A.settings_file = g_build_filename(config, "settings.ini", NULL);
    A.settings = g_key_file_new();
    g_key_file_load_from_file(A.settings, A.settings_file, G_KEY_FILE_KEEP_COMMENTS, NULL);
    harness_dirs(shipped, mine);
    g_free(data); g_free(config); g_free(state); g_free(mine);
    A.port = env_int("DS4_PORT", 8000);
    A.context = env_int("DS4_CTX", 32768);
    A.stick = true;
    A.pending = g_ptr_array_new_with_free_func(pending_free);
    A.news = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    A.known = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, free_known);
    A.bg = g_thread_pool_new(run_job, NULL, 1, FALSE, NULL);
    A.io = g_thread_pool_new(run_job, NULL, 1, FALSE, NULL);
    A.watch = g_thread_pool_new(run_job, NULL, 1, FALSE, NULL);
}
static void add_actions(void) {
    static const GActionEntry all[] = {{.name = "open", .activate = on_open_folder}, {.name = "new", .activate = on_new}, {.name = "attach", .activate = on_attach}, {.name = "stop", .activate = on_stop},
        {.name = "harnesses", .activate = on_harnesses}, {.name = "start-server", .activate = on_start_server}, {.name = "ds4", .activate = on_ds4}, {.name = "side", .activate = on_side},
        {.name = "details", .activate = on_details}, {.name = "quit", .activate = on_quit}, {.name = "model", .activate = on_model, .parameter_type = "s", .state = "''"}};
    static const char *const keys[][2] = {{"app.open", "<Control>o"}, {"app.new", "<Control>n"}, {"app.attach", "<Control><Shift>a"}, {"app.stop", "<Control>period"}, {"app.harnesses", "<Control><Shift>h"},
        {"app.side", "F9"}, {"app.details", "<Control>d"}, {"app.quit", "<Control>q"}};
    g_action_map_add_action_entries(G_ACTION_MAP(A.gtk), all, G_N_ELEMENTS(all), NULL);
    for (size_t i = 0; i < G_N_ELEMENTS(keys); i++) gtk_application_set_accels_for_action(A.gtk, keys[i][0], (const char *[]){keys[i][1], NULL});
}
static bool ready(void) {                      /* false when the window was already there */
    if (A.window) { gtk_window_present(GTK_WINDOW(A.window)); return false; }
    char *dir = own_folder(), *shipped = g_build_filename(dir, "harnesses", NULL);
    prepare(dir, shipped);
    g_free(dir);
    g_free(shipped);
    add_actions();
    build_window();
    send_to(A.io, warm_up, NULL);              /* for the first command */
    poll_server();
    g_timeout_add_seconds(2, on_poll, NULL);
    on_sample(NULL);
    g_timeout_add(500, on_sample, NULL);
    return true;
}
static void on_activate(GApplication *g, gpointer data) {
    (void)g; (void)data;
    if (!ready()) return;
    char *last = get("folder");
    if (!last || !open_folder(last)) on_open_folder(NULL, NULL, NULL);
    g_free(last);
}
/* Files and folders given on the command line, or opened with the app. */
static void on_open(GApplication *g, GFile **files, int n, const char *hint, gpointer data) {
    (void)hint;
    bool folder = false;
    ready();
    for (int pass = 0; pass < 2; pass++) for (int i = 0; i < n; i++) {
        char *path = g_file_get_path(files[i]);
        bool dir = path && g_file_test(path, G_FILE_TEST_IS_DIR);
        if (path && dir && !pass) folder = open_folder(path) || folder;
        if (path && !dir && pass) {
            if (A.model.online) load(path, NULL);
            else { if (!A.later) A.later = g_ptr_array_new_with_free_func(g_free); g_ptr_array_add(A.later, g_strdup(path)); } /* once the model answers */
        }
        g_free(path);
    }
    if (!folder && !A.now) { char *last = get("folder"); if (!last || !open_folder(last)) on_open_folder(NULL, NULL, NULL); g_free(last); }
    (void)g; (void)data;
}
static void stop_work(void *data) { (void)data; server_stop(A.server); A.server = 0; } /* only the server started here */
static void on_shutdown(GApplication *g, gpointer data) {
    (void)g; (void)data;
    if (!A.settings) return;                   /* this was only a message to the open app */
    harnesses_flush();
    if (A.working && A.working != A.now) chat_close(A.working);
    if (A.now && A.now->agent) { agent_free(A.now->agent); A.now->agent = NULL; }
    A.working = NULL;
    send_to(A.bg, stop_work, NULL);
    g_thread_pool_free(A.watch, FALSE, TRUE);
    g_thread_pool_free(A.io, FALSE, TRUE);
    g_thread_pool_free(A.bg, FALSE, TRUE);
}
static gboolean on_signal(gpointer data) { (void)data; g_application_quit(G_APPLICATION(A.gtk)); return G_SOURCE_CONTINUE; }
int main(int argc, char **argv) {
    A.gtk = gtk_application_new(APP_ID, G_APPLICATION_HANDLES_OPEN);
    g_signal_connect(A.gtk, "activate", G_CALLBACK(on_activate), NULL);
    g_signal_connect(A.gtk, "open", G_CALLBACK(on_open), NULL);
    g_signal_connect(A.gtk, "shutdown", G_CALLBACK(on_shutdown), NULL);
    g_unix_signal_add(SIGINT, on_signal, NULL);
    g_unix_signal_add(SIGTERM, on_signal, NULL);
    int status = g_application_run(G_APPLICATION(A.gtk), argc, argv);
    return status;
}
