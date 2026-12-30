/* The Harnesses window. What a harness is and what a change does to it is
 * decided in core/harness.c: here it is only shown. */
#include "ui.h"
#include <stdlib.h>
#include <string.h>
#include "../../core/tools.h"

static const char *const levels[] = {"off", "low", "high"};
static struct {
    GtkWidget *window, *list, *name, *extends, *reasoning, *origin, *own, *error, *fold, *inherited, *prompt, *tools, *adds;
    harness_entry *all;
    size_t count;
    harness_file *file;
    GPtrArray *bases;                          /* the ids in the "extends" list; NULL for none */
    bool filling, dirty;
    guint timer;
    char *folder, *shipped;                    /* where to try an MCP server; the harnesses of the app */
    void (*changed)(void);
} H;

static void open_entry(void);
static void fill(const char *problem);
static bool on(GtkWidget *check) { return gtk_check_button_get_active(GTK_CHECK_BUTTON(check)); }
static const harness_entry *entry(void) {
    GtkListBoxRow *r = gtk_list_box_get_selected_row(GTK_LIST_BOX(H.list));
    int i = r ? gtk_list_box_row_get_index(r) : -1;
    return i >= 0 && (size_t)i < H.count ? &H.all[i] : NULL;
}

/* ---- The list ---- */

static void read_all(const char *wanted) {
    size_t at = 0;
    char *id = g_strdup(wanted);               /* it may be in what is freed here */
    H.filling = true;
    harness_list_free(H.all, H.count);
    H.count = harness_list(&H.all);
    ui_clear(H.list);
    for (size_t i = 0; i < H.count; i++) {
        const harness_entry *e = &H.all[i];
        GtkWidget *row = gtk_list_box_row_new(), *in = ui_box(GTK_ORIENTATION_HORIZONTAL, 8, gtk_image_new_from_icon_name(e->problem ? "dialog-warning-symbolic" : ui_icon(e->icon)), ui_line(e->name, NULL), NULL);
        gtk_widget_set_margin_start(in, e->depth * 16);
        gtk_list_box_row_set_child(GTK_LIST_BOX_ROW(row), in);
        gtk_widget_set_tooltip_text(row, e->problem);
        gtk_list_box_append(GTK_LIST_BOX(H.list), row);
        if (id && !strcmp(e->id, id)) at = i;
    }
    if (H.count) gtk_list_box_select_row(GTK_LIST_BOX(H.list), gtk_list_box_get_row_at_index(GTK_LIST_BOX(H.list), (int)at));
    H.filling = false;
    g_free(id);
}
static void reload(const char *wanted) { read_all(wanted); open_entry(); }
static void on_selected(GtkListBox *box, GtkListBoxRow *row, gpointer data) {
    (void)box; (void)data;
    if (H.filling || !row) return;
    int i = gtk_list_box_row_get_index(row);
    char *id = i >= 0 && (size_t)i < H.count ? g_strdup(H.all[i].id) : NULL;
    if (H.dirty) { harnesses_flush(); read_all(id); } /* a new name may have moved it */
    g_free(id);
    open_entry();
}

/* ---- One harness ---- */

static void open_entry(void) {
    char err[ERR_MAX] = "";
    const harness_entry *e = entry();
    harness_file_free(H.file);
    H.file = e ? harness_read(e->id, err) : NULL;
    fill(err);
}
static void say(const char *s) { gtk_label_set_text(GTK_LABEL(H.error), s ? s : ""); gtk_widget_set_visible(H.error, s && *s); }
/* Saves, or shows why not. */
static bool save(void) {
    char err[ERR_MAX] = "";
    bool ok = H.file && harness_save(H.file, err);
    H.dirty = false;
    if (ok) { reload(H.file->id); if (H.changed) H.changed(); }
    else fill(err);
    return ok;
}
static gboolean later(gpointer data) { (void)data; H.timer = 0; harnesses_flush(); return G_SOURCE_REMOVE; }
/* Text is saved a moment after the last key, without touching what is being typed in. */
static void typed(void) {
    if (H.filling || !H.file || !H.file->mine) return;
    H.dirty = true;
    if (H.timer) g_source_remove(H.timer);
    H.timer = g_timeout_add(600, later, NULL);
}
void harnesses_flush(void) {
    char err[ERR_MAX] = "";
    if (H.timer) { g_source_remove(H.timer); H.timer = 0; }
    if (!H.dirty || !H.file) return;
    H.dirty = false;
    char *text = ui_text(H.prompt);
    harness_set(&H.file->name, gtk_editable_get_text(GTK_EDITABLE(H.name)));
    harness_set(&H.file->prompt, text);
    g_free(text);
    bool ok = harness_save(H.file, err);
    say(err);
    if (!ok) return;
    read_all(H.file->id);
    if (H.changed) H.changed();
}
static void on_typed(GtkWidget *w, gpointer data) { (void)w; (void)data; typed(); }
static void on_extends(GtkDropDown *d, GParamSpec *p, gpointer data) {
    guint i = gtk_drop_down_get_selected(d);
    (void)p; (void)data;
    if (H.filling || !H.file || i >= H.bases->len) return;
    char *id = g_strdup(H.bases->pdata[i]), *old = g_strdup(H.file->extends);
    harnesses_flush();
    harness_set(&H.file->extends, id);
    if (!save()) {
        char *why = g_strdup(gtk_label_get_text(GTK_LABEL(H.error)));
        harness_set(&H.file->extends, old);
        fill(why);
        g_free(why);
    }
    g_free(id);
    g_free(old);
}
static void on_reasoning(GtkDropDown *d, GParamSpec *p, gpointer data) {
    guint i = gtk_drop_down_get_selected(d);
    (void)p; (void)data;
    if (H.filling || !H.file || i > 3) return;
    harnesses_flush();
    harness_set(&H.file->reasoning, i ? levels[i - 1] : NULL);
    save();
}
static void on_tool(GtkCheckButton *b, gpointer data) {
    char *name = g_strdup(gtk_check_button_get_label(b));
    bool use = gtk_check_button_get_active(b);
    (void)data;
    if (!H.filling && H.file) { harnesses_flush(); harness_switch_tool(H.file, name, use); save(); }
    g_free(name);
}
static void on_edit_command(GtkButton *b, gpointer data);
static void on_edit_server(GtkButton *b, gpointer data);
static void tool_row(const char *name, const char *about, const char *from, bool use, tool_kind own, bool mine) {
    char *first = g_strndup(about, strcspn(about, "\n"));
    GtkWidget *b = gtk_check_button_new_with_label(name), *d = ui_line(first, "dim small"), *f = ui_line(from, "dim small"), *line = ui_box(GTK_ORIENTATION_HORIZONTAL, 8, b, d, f, NULL);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(b), use);
    gtk_widget_set_sensitive(b, mine && own == TOOL_NATIVE); /* one's own commands are changed or removed, not switched off */
    g_signal_connect(b, "toggled", G_CALLBACK(on_tool), NULL);
    gtk_widget_set_tooltip_text(d, about);
    gtk_widget_set_hexpand(d, TRUE);
    gtk_label_set_ellipsize(GTK_LABEL(f), PANGO_ELLIPSIZE_NONE);
    if (mine && own != TOOL_NATIVE) {
        GtkWidget *edit = ui_button("Edit…", own == TOOL_COMMAND ? G_CALLBACK(on_edit_command) : G_CALLBACK(on_edit_server), NULL);
        g_object_set_data_full(G_OBJECT(edit), "tool", g_strdup(name), g_free);
        gtk_box_append(GTK_BOX(line), edit);
    }
    gtk_box_append(GTK_BOX(H.tools), line);
    g_free(first);
}
static void fill_tools(const harness *h, bool mine) {
    GHashTable *shown = g_hash_table_new(g_str_hash, g_str_equal);
    for (size_t i = 0; i < h->tool_count; i++) {
        const harness_tool *t = &h->tools[i];
        bool here = false;
        for (size_t k = 0; k < H.file->command_count; k++) here |= t->kind == TOOL_COMMAND && !strcmp(H.file->commands[k].name, t->name);
        for (size_t k = 0; k < H.file->server_count; k++) here |= t->kind == TOOL_SERVER && !strcmp(H.file->servers[k].command, t->command);
        char *about = t->kind == TOOL_SERVER ? g_strdup_printf("MCP: %s", t->command) : g_strdup(t->description && *t->description ? t->description : t->command ? t->command : "");
        bool other = strcmp(t->from, H.file->name) != 0, asks = t->ask && !(t->kind == TOOL_NATIVE && (!strcmp(t->name, "write") || !strcmp(t->name, "edit")));
        char *from = g_strdup_printf("%s%s%s%s", other ? "from " : "", other ? t->from : "", other && asks ? "  ·  " : "", asks ? "asks you" : "");
        tool_row(t->name, about, from, true, here ? t->kind : TOOL_NATIVE, mine);
        g_hash_table_add(shown, t->name);
        g_free(about);
        g_free(from);
    }
    if (mine) {
        for (size_t i = 0; i < H.file->without_count; i++) if (g_hash_table_add(shown, H.file->without[i])) tool_row(H.file->without[i], "", "inherited, switched off", false, TOOL_NATIVE, true);
        const char *name, *about, *text;
        bool asks;
        for (size_t i = 0; (name = tool_native_name(i)); i++) if (!g_hash_table_contains(shown, name) && tool_native(name, &about, &text, &asks)) {
            char *s = g_strndup(about, strcspn(about, "\""));
            tool_row(name, s, "", false, TOOL_NATIVE, true);
            g_free(s);
        }
    }
    g_hash_table_destroy(shown);
}
static void fill(const char *problem) {
    const harness_entry *e = entry();
    bool mine = H.file && H.file->mine, custom = e && e->shipped && e->mine, itself = H.file && H.file->extends && !strcmp(H.file->extends, H.file->id);
    harness *h = H.file ? harness_preview(H.file) : NULL;
    H.filling = true;
    H.dirty = false;
    gtk_editable_set_text(GTK_EDITABLE(H.name), H.file ? H.file->name : e ? e->id : "");
    gtk_widget_set_sensitive(H.name, mine);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(H.prompt)), H.file && H.file->prompt ? H.file->prompt : "", -1);
    gtk_text_view_set_editable(GTK_TEXT_VIEW(H.prompt), mine);

    GtkStringList *names = gtk_string_list_new(NULL);
    guint at = 0;
    g_ptr_array_set_size(H.bases, 0);
    if (itself) {
        char *s = g_strdup_printf("the original %s", H.file->name);
        gtk_string_list_append(names, s);
        g_ptr_array_add(H.bases, g_strdup(H.file->extends));
        g_free(s);
    } else {
        gtk_string_list_append(names, "Nothing");
        g_ptr_array_add(H.bases, NULL);
        for (size_t i = 0; i < H.count; i++) if (H.file && strcmp(H.all[i].id, H.file->id)) {
            if (H.file->extends && !strcmp(H.all[i].id, H.file->extends)) at = H.bases->len;
            gtk_string_list_append(names, H.all[i].name);
            g_ptr_array_add(H.bases, g_strdup(H.all[i].id));
        }
    }
    gtk_drop_down_set_model(GTK_DROP_DOWN(H.extends), G_LIST_MODEL(names));
    gtk_drop_down_set_selected(GTK_DROP_DOWN(H.extends), at);
    gtk_widget_set_sensitive(H.extends, mine && !itself);

    harness *base = H.file ? harness_preview(&(harness_file){.id = H.file->id, .name = H.file->name, .extends = H.file->extends, .prompt = "", .folder = H.file->folder}) : NULL; /* without its own choice */
    char *none = base && base->think != THINK_UNSET ? g_strdup_printf("Inherited (%s)", levels[base->think]) : g_strdup("As in Settings");
    GtkStringList *choices = gtk_string_list_new((const char *const[]){none, "Off", "Low", "High", NULL});
    harness_free(base);
    g_free(none);
    at = 0;
    for (guint i = 0; H.file && H.file->reasoning && i < 3; i++) if (!strcmp(H.file->reasoning, levels[i])) at = i + 1;
    gtk_drop_down_set_model(GTK_DROP_DOWN(H.reasoning), G_LIST_MODEL(choices));
    gtk_drop_down_set_selected(GTK_DROP_DOWN(H.reasoning), at);
    gtk_widget_set_sensitive(H.reasoning, mine);

    gtk_label_set_text(GTK_LABEL(H.origin), custom ? "Your version of a harness that comes with the app. The ones that extend it follow your changes." : mine ? "Yours."
        : "Comes with the app. To change it, customize it or make a new one from it.");
    gtk_button_set_label(GTK_BUTTON(H.own), custom ? "Restore Original" : mine || (e && !e->shipped) ? "Move to Trash" : "Customize");
    say(problem && *problem ? problem : h ? h->problem : NULL);
    bool some = h && h->inherited && *h->inherited;
    GtkStringObject *from = gtk_drop_down_get_selected_item(GTK_DROP_DOWN(H.extends));
    char *title = g_strdup_printf("Inherited from %s, before these", from ? gtk_string_object_get_string(from) : "");
    gtk_expander_set_label(GTK_EXPANDER(H.fold), title);
    gtk_widget_set_visible(H.fold, some);
    ui_code_set(H.inherited, some ? h->inherited : "");
    g_free(title);
    g_object_unref(names);
    g_object_unref(choices);
    gtk_widget_set_visible(H.adds, mine);
    ui_clear(H.tools);
    if (h) { fill_tools(h, mine); harness_free(h); }
    H.filling = false;
}

/* ---- Forms ---- */

typedef struct form {
    GtkWidget *window, *name, *about, *run, *params, *ask, *pictures, *connect, *spin, *note, *list;
    GPtrArray *tools;                          /* the check buttons, with their name as data */
    char *old, *from;
    void (*done)(struct form *f, bool remove);
    atomic_bool stop;
    int refs;
} form;
static void form_unref(form *f) {
    if (--f->refs) return;
    if (f->tools) g_ptr_array_free(f->tools, TRUE);
    g_free(f->old);
    g_free(f->from);
    g_free(f);
}
static void form_closed(GtkWidget *w, form *f) { (void)w; atomic_store(&f->stop, true); f->window = NULL; form_unref(f); }
static void form_cancel(GtkButton *b, form *f) { (void)b; gtk_window_destroy(GTK_WINDOW(f->window)); }
static void form_finish(form *f, bool remove) { f->refs++; f->done(f, remove); if (f->window) gtk_window_destroy(GTK_WINDOW(f->window)); form_unref(f); }
static void form_ok(GtkWidget *w, form *f) { (void)w; form_finish(f, false); }
static void form_remove(GtkButton *b, form *f) { (void)b; form_finish(f, true); }
static form *form_new(const char *title, const char *about, GtkWidget *page, const char *yes, bool removable, void (*done)(form *, bool)) {
    form *f = g_new0(form, 1);
    GtkWidget *line = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8), *ok = ui_button(yes, G_CALLBACK(form_ok), f), *cancel = ui_button("Cancel", G_CALLBACK(form_cancel), f), *top = ui_label(about, "dim small");
    f->refs = 1;
    f->done = done;
    gtk_widget_add_css_class(ok, "suggested-action");
    gtk_label_set_max_width_chars(GTK_LABEL(top), 64);
    if (removable) {
        GtkWidget *r = ui_button("Remove", G_CALLBACK(form_remove), f);
        gtk_widget_add_css_class(r, "destructive-action");
        gtk_box_append(GTK_BOX(line), r);
    }
    gtk_widget_set_hexpand(cancel, TRUE);
    gtk_widget_set_halign(cancel, GTK_ALIGN_END);
    gtk_box_append(GTK_BOX(line), cancel);
    gtk_box_append(GTK_BOX(line), ok);
    gtk_box_prepend(GTK_BOX(page), top);
    gtk_widget_set_margin_top(line, 10);
    gtk_box_append(GTK_BOX(page), line);
    gtk_widget_add_css_class(page, "page");
    f->window = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(f->window), title);
    gtk_window_set_modal(GTK_WINDOW(f->window), TRUE);
    gtk_window_set_transient_for(GTK_WINDOW(f->window), GTK_WINDOW(H.window));
    gtk_window_set_default_size(GTK_WINDOW(f->window), 500, -1);
    gtk_window_set_child(GTK_WINDOW(f->window), page);
    g_signal_connect(f->window, "destroy", G_CALLBACK(form_closed), f);
    return f;
}
static GtkWidget *field(GtkWidget *page, const char *caption, const char *value, const char *hint) {
    GtkWidget *e = gtk_entry_new();
    gtk_editable_set_text(GTK_EDITABLE(e), value ? value : "");
    gtk_entry_set_placeholder_text(GTK_ENTRY(e), hint);
    if (caption) gtk_box_append(GTK_BOX(page), ui_line(caption, "dim small"));
    gtk_box_append(GTK_BOX(page), e);
    return e;
}
static const char *said(GtkWidget *entry_) { return gtk_editable_get_text(GTK_EDITABLE(entry_)); }

static void create(const char *name, const char *from, bool customize) {
    char err[ERR_MAX] = "";
    harness_file *f = harness_new(from, name, customize, err);
    if (!f) { fill(err); return; }
    harness_file_free(H.file);
    H.file = f;
    save();
}
static void new_done(form *f, bool remove) { (void)remove; if (!ui_blank(said(f->name))) create(said(f->name), f->from, false); }
static void on_create(GtkButton *b, gpointer data) {
    (void)b; (void)data;
    harnesses_flush();
    if (!H.file) return;
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6), *name = field(page, NULL, "", "Name");
    char *title = g_strdup_printf("New harness from %s", H.file->name);
    form *f = form_new(title, "It gets its instructions and tools, also when they change later. You add or remove what you want.", page, "Create", false, new_done);
    f->name = name;
    f->from = g_strdup(H.file->id);
    g_signal_connect(name, "activate", G_CALLBACK(form_ok), f);
    gtk_window_present(GTK_WINDOW(f->window));
    g_free(title);
}
/* Customize, restore the original, or throw away. */
static void on_own(GtkButton *b, gpointer data) {
    (void)b; (void)data;
    harnesses_flush();
    const harness_entry *e = entry();
    if (!e) return;
    char *id = g_strdup(e->id), folder[1100];
    size_t next = (size_t)(e - H.all) + 1;
    if (!e->mine) create("", id, true);
    else if (!e->shipped && next < H.count && H.all[next].depth > e->depth) {
        char *why = g_strdup_printf("%s extends this one: make it extend something else first.", H.all[next].name);
        fill(why);
        g_free(why);
    } else {
        GError *err = NULL;
        harness_folder(id, folder, sizeof folder);
        GFile *f = g_file_new_for_path(folder);
        if (!g_file_trash(f, NULL, &err)) { fill(err->message); g_error_free(err); }
        else { reload(id); if (H.changed) H.changed(); }
        g_object_unref(f);
    }
    g_free(id);
}
static void on_reveal(GtkButton *b, gpointer data) {
    const harness_entry *e = entry();
    char folder[1100];
    (void)b; (void)data;
    if (!e) return;
    if (e->mine) harness_folder(e->id, folder, sizeof folder);
    else g_snprintf(folder, sizeof folder, "%s/%s", H.shipped, e->id);
    GFile *f = g_file_new_for_path(folder);
    GtkFileLauncher *l = gtk_file_launcher_new(f);
    gtk_file_launcher_launch(l, GTK_WINDOW(H.window), NULL, NULL, NULL);
    g_object_unref(l);
    g_object_unref(f);
}
/* Saves the change, or goes back to what is on disk and says why. */
static void keep(void) {
    if (save()) return;
    char *why = g_strdup(gtk_label_get_text(GTK_LABEL(H.error)));
    open_entry();
    fill(why);
    g_free(why);
}

static void command_done(form *f, bool remove) {
    if (!H.file) return;
    if (remove) { harness_put_command(H.file, f->old, NULL); save(); return; }
    char *text = ui_text(f->params), **lines = g_strsplit(text, "\n", -1), *run = ui_text(f->run), *name = g_strstrip(g_strdup(said(f->name)));
    GPtrArray *ps = g_ptr_array_new_with_free_func(g_free);
    for (char **l = lines; *l; l++) if (!ui_blank(*l)) {
        char *colon = strchr(*l, ':');
        if (colon) *colon = 0;
        g_ptr_array_add(ps, g_strstrip(g_strdup(*l)));
        g_ptr_array_add(ps, g_strstrip(g_strdup(colon ? colon + 1 : "")));
    }
    harness_command c = {.name = name, .description = (char *)said(f->about), .command = run, .params = (char **)ps->pdata, .param_count = ps->len, .ask = on(f->ask)};
    harness_put_command(H.file, f->old, &c);
    keep();
    g_ptr_array_free(ps, TRUE);
    g_strfreev(lines);
    g_free(text); g_free(run); g_free(name);
}
static GtkWidget *text_field(GtkWidget *page, const char *caption, const char *value, int height) {
    GtkWidget *v = gtk_text_view_new(), *s = gtk_scrolled_window_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(v), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_monospace(GTK_TEXT_VIEW(v), TRUE);
    gtk_text_view_set_accepts_tab(GTK_TEXT_VIEW(v), FALSE);
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(v)), value, -1);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(s), v);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(s), height);
    gtk_scrolled_window_set_has_frame(GTK_SCROLLED_WINDOW(s), TRUE);
    gtk_box_append(GTK_BOX(page), ui_line(caption, "dim small"));
    gtk_box_append(GTK_BOX(page), s);
    return v;
}
static void command_form(const harness_command *c) {
    GString *ps = g_string_new(NULL);
    for (size_t i = 0; c && i + 1 < c->param_count; i += 2) g_string_append_printf(ps, "%s%s: %s", i ? "\n" : "", c->params[i], c->params[i + 1]);
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    GtkWidget *name = field(page, "Name", c ? c->name : "", "test"), *about = field(page, "What it does, for the model", c ? c->description : "", "Run the tests of the project.");
    GtkWidget *run = text_field(page, "Shell command, run in the project folder, like: npm test -- \"$path\"", c ? c->command : "", 48);
    GtkWidget *params = text_field(page, "Parameters the model can give, one per line, as name: meaning", ps->str, 66), *asks = gtk_check_button_new_with_label("Ask me before each use");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(asks), !c || c->ask);
    gtk_box_append(GTK_BOX(page), asks);
    form *f = form_new(c ? "Command" : "New command", "A tool that runs one command. In the command a parameter is \"$name\", always in double quotes.", page, c ? "Save" : "Add", c != NULL, command_done);
    f->name = name; f->about = about; f->run = run; f->params = params; f->ask = asks;
    f->old = c ? g_strdup(c->name) : NULL;
    gtk_window_present(GTK_WINDOW(f->window));
    g_string_free(ps, TRUE);
}
static void on_add_command(GtkButton *b, gpointer data) { (void)b; (void)data; harnesses_flush(); command_form(NULL); }
static void on_edit_command(GtkButton *b, gpointer data) {
    const char *name = g_object_get_data(G_OBJECT(b), "tool");
    (void)data;
    harnesses_flush();
    for (size_t i = 0; i < H.file->command_count; i++) if (!strcmp(name, H.file->commands[i].name)) { command_form(&H.file->commands[i]); return; }
}

/* An MCP server: its command, then the tools to take from it. */
static void add_offer(form *f, const char *name, const char *about, bool use) {
    GtkWidget *b = gtk_check_button_new_with_label(name);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(b), use);
    gtk_widget_set_tooltip_text(b, about);
    g_ptr_array_add(f->tools, b);
    gtk_box_append(GTK_BOX(f->list), b);
    if (*about) {
        GtkWidget *l = ui_line(about, "dim small");
        gtk_widget_set_margin_start(l, 26);
        gtk_box_append(GTK_BOX(f->list), l);
    }
}
typedef struct { form *f; char *command, *home, *folder; buf found; bool ok; char err[ERR_MAX]; } offer_job;
static gboolean offered(gpointer data) {
    offer_job *j = data;
    form *f = j->f;
    if (f->window) {
        gtk_spinner_stop(GTK_SPINNER(f->spin));
        gtk_widget_set_sensitive(f->connect, TRUE);
        gtk_label_set_text(GTK_LABEL(f->note), j->ok ? "Choose the ones to use." : j->err);
        gtk_widget_set_tooltip_text(f->note, j->ok ? NULL : j->err);
        if (j->ok) {
            GHashTable *was = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
            for (guint i = 0; i < f->tools->len; i++) if (on(f->tools->pdata[i])) g_hash_table_add(was, g_strdup(gtk_check_button_get_label(f->tools->pdata[i])));
            g_ptr_array_set_size(f->tools, 0);
            ui_clear(f->list);
            char **lines = g_strsplit(buf_str(&j->found), "\n", -1);
            for (char **l = lines; *l; l++) if (**l) {
                char *tab = strchr(*l, '\t');
                if (tab) *tab = 0;
                add_offer(f, *l, tab ? tab + 1 : "", g_hash_table_contains(was, *l));
            }
            g_strfreev(lines);
            g_hash_table_destroy(was);
        }
    }
    form_unref(f);
    buf_free(&j->found);
    g_free(j->command); g_free(j->home); g_free(j->folder); g_free(j);
    return G_SOURCE_REMOVE;
}
static gpointer offer_work(gpointer data) {
    offer_job *j = data;
    j->ok = harness_ask_server(j->command, j->home, j->folder, &j->f->stop, &j->found, j->err);
    g_idle_add(offered, j);
    return NULL;
}
static void on_connect(GtkButton *b, form *f) {
    if (ui_blank(said(f->run))) return;
    offer_job *j = g_new0(offer_job, 1);
    *j = (offer_job){.f = f, .command = g_strdup(said(f->run)), .home = g_strdup(H.file && H.file->folder ? H.file->folder : ""), .folder = g_strdup(H.folder)};
    f->refs++;
    gtk_widget_set_sensitive(GTK_WIDGET(b), FALSE);
    gtk_label_set_text(GTK_LABEL(f->note), "Starting it: the first time it may download…");
    gtk_spinner_start(GTK_SPINNER(f->spin));
    g_thread_unref(g_thread_new("offer", offer_work, j));
}
static void server_done(form *f, bool remove) {
    if (!H.file) return;
    if (remove) { harness_put_server(H.file, f->old, NULL); save(); return; }
    GPtrArray *names = g_ptr_array_new();
    for (guint i = 0; i < f->tools->len; i++) if (on(f->tools->pdata[i])) g_ptr_array_add(names, (gpointer)gtk_check_button_get_label(f->tools->pdata[i]));
    harness_server s = {.command = (char *)said(f->run), .tools = (char **)names->pdata, .tool_count = names->len, .ask = on(f->ask), .pictures = on(f->pictures)};
    harness_put_server(H.file, f->old, &s);
    keep();
    g_ptr_array_free(names, TRUE);
}
static void server_form(const harness_server *s) {
    GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6), *run = field(page, "Command that starts the server", s ? s->command : "", "npx -y @playwright/mcp@latest --headless");
    form *f = form_new(s ? "MCP server" : "New MCP server", "It is a program with your permissions: it can read your files and use the network. Add only one you trust.", page, s ? "Save" : "Add", s != NULL, server_done);
    f->run = run;
    f->old = s ? g_strdup(s->command) : NULL;
    f->tools = g_ptr_array_new();
    f->list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    f->connect = ui_button("List Its Tools", G_CALLBACK(on_connect), f);
    f->spin = gtk_spinner_new();
    f->note = ui_line(s ? "" : "Take only the tools you need: each one slows the model down.", "dim small");
    gtk_widget_set_hexpand(f->note, TRUE);
    GtkWidget *box = gtk_scrolled_window_new();
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(box), 190);
    gtk_scrolled_window_set_has_frame(GTK_SCROLLED_WINDOW(box), TRUE);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(box), f->list);
    gtk_widget_add_css_class(f->list, "page");
    f->ask = gtk_check_button_new_with_label("Ask me before each use");
    f->pictures = gtk_check_button_new_with_label("Give it the last picture I attached");
    gtk_check_button_set_active(GTK_CHECK_BUTTON(f->ask), !s || s->ask);
    gtk_check_button_set_active(GTK_CHECK_BUTTON(f->pictures), s && s->pictures);
    for (size_t i = 0; s && i < s->tool_count; i++) add_offer(f, s->tools[i], "", true);
    GtkWidget *put[] = {ui_box(GTK_ORIENTATION_HORIZONTAL, 8, f->connect, f->spin, f->note, NULL), box, f->ask, f->pictures}, *after = run;
    for (size_t i = 0; i < G_N_ELEMENTS(put); after = put[i++]) gtk_box_insert_child_after(GTK_BOX(page), put[i], after);
    gtk_window_present(GTK_WINDOW(f->window));
}
static void on_add_server(GtkButton *b, gpointer data) { (void)b; (void)data; harnesses_flush(); server_form(NULL); }
static void on_edit_server(GtkButton *b, gpointer data) {
    const char *name = g_object_get_data(G_OBJECT(b), "tool");
    (void)data;
    harnesses_flush();
    for (size_t i = 0; i < H.file->server_count; i++) for (size_t k = 0; k < H.file->servers[i].tool_count; k++)
        if (!strcmp(name, H.file->servers[i].tools[k])) { server_form(&H.file->servers[i]); return; }
}

/* ---- Window ---- */

static gboolean on_close(GtkWindow *w, gpointer data) { (void)data; harnesses_flush(); gtk_widget_set_visible(GTK_WIDGET(w), FALSE); return TRUE; }
static void build(GtkWindow *parent) {
    H.bases = g_ptr_array_new_with_free_func(g_free);
    H.window = gtk_window_new();
    gtk_window_set_title(GTK_WINDOW(H.window), "Harnesses");
    gtk_window_set_default_size(GTK_WINDOW(H.window), 900, 660);
    gtk_window_set_transient_for(GTK_WINDOW(H.window), parent);
    gtk_window_set_destroy_with_parent(GTK_WINDOW(H.window), TRUE);
    g_signal_connect(H.window, "close-request", G_CALLBACK(on_close), NULL);

    H.list = gtk_list_box_new();
    gtk_widget_add_css_class(H.list, "navigation-sidebar");
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(H.list), GTK_SELECTION_BROWSE);
    g_signal_connect(H.list, "row-selected", G_CALLBACK(on_selected), NULL);
    GtkWidget *left = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(left), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(left), H.list);
    gtk_widget_set_size_request(left, 230, -1);

    H.name = gtk_entry_new();
    gtk_widget_add_css_class(H.name, "strong");
    g_signal_connect(H.name, "changed", G_CALLBACK(on_typed), NULL);
    H.extends = gtk_drop_down_new(NULL, NULL);
    g_signal_connect(H.extends, "notify::selected", G_CALLBACK(on_extends), NULL);
    H.reasoning = gtk_drop_down_new(NULL, NULL);
    g_signal_connect(H.reasoning, "notify::selected", G_CALLBACK(on_reasoning), NULL);
    H.origin = ui_label("", "dim small");
    H.own = ui_button("", G_CALLBACK(on_own), NULL);
    H.error = ui_label("", "bad small");
    H.inherited = ui_code(NULL);
    H.fold = gtk_expander_new("");
    gtk_expander_set_child(GTK_EXPANDER(H.fold), H.inherited);
    GtkWidget *box = gtk_scrolled_window_new();
    H.prompt = gtk_text_view_new();
    gtk_text_view_set_wrap_mode(GTK_TEXT_VIEW(H.prompt), GTK_WRAP_WORD_CHAR);
    g_signal_connect(gtk_text_view_get_buffer(GTK_TEXT_VIEW(H.prompt)), "changed", G_CALLBACK(on_typed), NULL);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(box), H.prompt);
    gtk_scrolled_window_set_min_content_height(GTK_SCROLLED_WINDOW(box), 170);
    gtk_scrolled_window_set_has_frame(GTK_SCROLLED_WINDOW(box), TRUE);
    H.tools = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    H.adds = ui_box(GTK_ORIENTATION_HORIZONTAL, 8, ui_button("Add Command…", G_CALLBACK(on_add_command), NULL), ui_button("Add MCP Server…", G_CALLBACK(on_add_server), NULL), NULL);
    GtkWidget *how = ui_line("Instructions", "strong"), *what = ui_line("Tools", "strong");
    gtk_widget_set_margin_top(how, 12);
    gtk_widget_set_margin_top(what, 12);
    GtkWidget *page = ui_box(GTK_ORIENTATION_VERTICAL, 9, H.name, ui_box(GTK_ORIENTATION_HORIZONTAL, 8, gtk_label_new("Extends"), H.extends, gtk_label_new("Reasoning"), H.reasoning, NULL), H.origin,
        ui_box(GTK_ORIENTATION_HORIZONTAL, 8, ui_button("New From This…", G_CALLBACK(on_create), NULL), H.own, ui_button("Open Folder", G_CALLBACK(on_reveal), NULL), NULL), H.error, how, H.fold, box,
        ui_label("{folder} becomes the project folder. Keep it short: the model reads it in every chat.", "dim small"), what, H.tools, H.adds,
        ui_label("Changes are saved as you make them and apply to new chats.", "dim small"), NULL);
    gtk_widget_add_css_class(page, "page");
    GtkWidget *right = gtk_scrolled_window_new();
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(right), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(right), page);
    gtk_widget_set_hexpand(right, TRUE);
    gtk_window_set_child(GTK_WINDOW(H.window), ui_box(GTK_ORIENTATION_HORIZONTAL, 0, left, gtk_separator_new(GTK_ORIENTATION_VERTICAL), right, NULL));
}
void harnesses_show(GtkWindow *parent, const char *folder, const char *shipped, void (*changed)(void)) {
    if (!H.window) build(parent);
    g_free(H.folder);
    H.folder = g_strdup(folder);
    g_free(H.shipped);
    H.shipped = g_strdup(shipped);
    H.changed = changed;
    harnesses_flush();
    reload(H.file ? H.file->id : NULL);
    gtk_window_present(GTK_WINDOW(H.window));
}
