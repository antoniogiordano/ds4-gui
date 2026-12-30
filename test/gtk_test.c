/* Drives the real window for Linux, without a model. Needs a display: xvfb-run is enough. */
#define main app_main
#include "../ui/linux/main.c"
#undef main
#include "../core/md.h"

#define CHECK(...) do { if (!(__VA_ARGS__)) { fprintf(stderr, "gtk_test.c:%d: %s\n", __LINE__, #__VA_ARGS__); exit(1); } } while (0)
#define UNTIL(...) do { for (int n_ = 0; n_ < 500 && !(__VA_ARGS__); n_++) { while (g_main_context_iteration(NULL, FALSE)) {} g_usleep(10000); } CHECK(__VA_ARGS__); } while (0)

static void settle_down(void) { for (int i = 0; i < 30; i++) { while (g_main_context_iteration(NULL, FALSE)) {} g_usleep(5000); } }
static GtkWidget *seek(GtkWidget *in, GType type, const char *text) { /* the first with that text, seen or not */
    if (g_type_is_a(G_OBJECT_TYPE(in), type)) {
        const char *s = GTK_IS_LABEL(in) ? gtk_label_get_text(GTK_LABEL(in)) : GTK_IS_BUTTON(in) ? gtk_button_get_label(GTK_BUTTON(in)) : GTK_IS_CHECK_BUTTON(in) ? gtk_check_button_get_label(GTK_CHECK_BUTTON(in)) : NULL;
        if (!text || (s && strstr(s, text))) return in;
    }
    for (GtkWidget *c = gtk_widget_get_first_child(in); c; c = gtk_widget_get_next_sibling(c)) { GtkWidget *f = seek(c, type, text); if (f) return f; }
    return NULL;
}
static void click(GtkWidget *in, const char *text) { GtkWidget *b = seek(in, GTK_TYPE_BUTTON, text); CHECK(b); g_signal_emit_by_name(b, "clicked"); settle_down(); }
static GtkWidget *other_window(const char *title) {
    GListModel *all = gtk_window_get_toplevels();
    for (guint i = 0; i < g_list_model_get_n_items(all); i++) {
        GtkWindow *w = g_list_model_get_item(all, i);
        g_object_unref(w);
        if (same(gtk_window_get_title(w), title)) return GTK_WIDGET(w);
    }
    return NULL;
}
static void item(int id, item_kind kind, const char *text) { on_event(A.now, &(agent_event){.type = EV_ITEM, .id = id, .kind = kind, .text = text}); }
static void add(int id, append_field f, const char *text) { on_event(A.now, &(agent_event){.type = EV_APPEND, .id = id, .field = f, .text = text}); }

static void markup(void) {                     /* whatever the model writes, Pango must accept it */
    static const char *const bits[] = {"*", "**", "_", "`", "``", "[", "](", "](https://a.b/?x=1&y=\"2\")", ")", "\\", "<b>", "&", "é", " ", "a", "\n"};
    GRand *r = g_rand_new_with_seed(7);
    for (int i = 0; i < 20000; i++) {
        GString *s = g_string_new(NULL);
        for (int k = g_rand_int_range(r, 1, 24); k; k--) g_string_append(s, bits[g_rand_int_range(r, 0, G_N_ELEMENTS(bits))]);
        char *m = md_markup(s->str, s->len);
        GtkWidget *l = strstr(m, "<a ") ? g_object_ref_sink(gtk_label_new(NULL)) : NULL; /* links are of GtkLabel, not of Pango */
        if (l) { gtk_label_set_markup(GTK_LABEL(l), m); CHECK(*gtk_label_get_text(GTK_LABEL(l))); g_object_unref(l); }
        else if (!pango_parse_markup(m, -1, 0, NULL, NULL, NULL, NULL)) { fprintf(stderr, "from: %s\nmade: %s\n", s->str, m); exit(1); }
        free(m);
        g_string_free(s, TRUE);
    }
    g_rand_free(r);
}
static void talking(const char *dir) {
    CHECK(gtk_widget_get_visible(A.start) && same(gtk_menu_button_get_label(GTK_MENU_BUTTON(A.harness_button)), "Code"));
    item(1, ITEM_USER, "hello <b>");
    item(2, ITEM_ASSISTANT, "");
    add(2, FIELD_REASONING, "let me think");
    settle_down();
    GtkWidget *fold = seek(A.now->log, GTK_TYPE_EXPANDER, NULL);
    CHECK(!gtk_widget_get_visible(A.start) && seek(A.now->log, GTK_TYPE_LABEL, "hello <b>"));
    CHECK(fold && gtk_expander_get_expanded(GTK_EXPANDER(fold)));
    add(2, FIELD_TEXT, "a **bold** & <x>\n```c\nint a;");
    settle_down();
    CHECK(!gtk_expander_get_expanded(GTK_EXPANDER(fold)) && seek(A.now->log, GTK_TYPE_LABEL, "a bold & <x>") && seek(A.now->log, GTK_TYPE_SCROLLED_WINDOW, NULL) && seek(A.now->log, GTK_TYPE_LABEL, "int a;"));
    add(2, FIELD_TEXT, "\n```\nend");
    settle_down();
    CHECK(seek(A.now->log, GTK_TYPE_LABEL, "end"));

    agent_event t = {.type = EV_ITEM, .id = 3, .kind = ITEM_TOOL, .status = TOOL_WAITING, .name = "bash", .title = "rm x", .detail = "rm x\nrm y"};
    on_event(A.now, &t);
    settle_down();
    row *r = g_hash_table_lookup(A.now->rows, GINT_TO_POINTER(3));
    GtkWidget *yes = seek(r->view, GTK_TYPE_BUTTON, "Allow"), *detail = seek(r->view, GTK_TYPE_LABEL, "rm y");
    CHECK(r->waiting && gtk_widget_get_mapped(yes) && gtk_widget_get_mapped(detail)); /* never ask about hidden content */
    CHECK(gtk_window_get_default_widget(GTK_WINDOW(A.window)) != yes);
    int height;
    gtk_widget_measure(gtk_widget_get_ancestor(detail, GTK_TYPE_SCROLLED_WINDOW), GTK_ORIENTATION_VERTICAL, 600, NULL, &height, NULL, NULL);
    CHECK(gtk_widget_get_height(gtk_widget_get_ancestor(detail, GTK_TYPE_SCROLLED_WINDOW)) >= height);
    t.status = TOOL_RUNNING;
    on_event(A.now, &t);
    settle_down();
    CHECK(!r->waiting && same(r->running, "bash rm x") && !gtk_widget_get_mapped(yes));
    t.status = TOOL_OK; t.output = "gone";
    on_event(A.now, &t);

    const char *options[] = {"One", "Two"};
    agent_event q = {.type = EV_ITEM, .id = 4, .kind = ITEM_TOOL, .status = TOOL_WAITING, .name = "ask", .title = "Which?", .options = options, .option_count = 2};
    on_event(A.now, &q);
    settle_down();
    r = g_hash_table_lookup(A.now->rows, GINT_TO_POINTER(4));
    GtkWidget *ok = seek(r->view, GTK_TYPE_BUTTON, "Answer"), *other = seek(r->view, GTK_TYPE_ENTRY, NULL);
    CHECK(r->asking && !gtk_widget_get_sensitive(ok));
    gtk_editable_set_text(GTK_EDITABLE(other), "  ");
    CHECK(!gtk_widget_get_sensitive(ok));
    gtk_editable_set_text(GTK_EDITABLE(other), "Three");
    CHECK(gtk_widget_get_sensitive(ok));
    g_signal_emit_by_name(ok, "clicked");
    CHECK(!r->asking);
    q.status = TOOL_OK; q.output = "The user wrote: \"Three\"";
    on_event(A.now, &q);
    settle_down();
    CHECK(seek(r->view, GTK_TYPE_LABEL, "You wrote: \"Three\""));

    for (int i = 10; i < 60; i++) item(i, ITEM_NOTE, "a note");
    settle_down();
    GtkAdjustment *v = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(A.scroll));
    CHECK(gtk_adjustment_get_upper(v) > gtk_adjustment_get_page_size(v) && gtk_adjustment_get_value(v) + gtk_adjustment_get_page_size(v) >= gtk_adjustment_get_upper(v) - 1);
    gtk_adjustment_set_value(v, 0);            /* who reads above stays there */
    item(60, ITEM_NOTE, "another");
    settle_down();
    CHECK(gtk_adjustment_get_value(v) == 0);
    CHECK(open_folder(dir) && !g_hash_table_size(A.now->rows) && gtk_widget_get_visible(A.start));
}
static void attaching(const char *dir) {
    char *note = g_build_filename(dir, "note.txt", NULL), *image = g_build_filename(dir, "photo é.png", NULL), *text;
    GdkPixbuf *p = gdk_pixbuf_new(GDK_COLORSPACE_RGB, TRUE, 8, 1600, 800);
    gdk_pixbuf_fill(p, 0xff0000ff);
    CHECK(g_file_set_contents(note, "hello", -1, NULL) && gdk_pixbuf_save(p, image, "png", NULL, NULL));
    load(note, NULL);
    CHECK(!A.pending->len && strstr(gtk_label_get_text(GTK_LABEL(A.error)), "Wait until"));
    A.model = (model_info){.online = true, .vision = true, .inject = true, .context = 32768};
    refresh();
    CHECK(!gtk_widget_get_sensitive(A.send));
    GSList two = {g_file_new_for_path(image), NULL}, one = {g_file_new_for_path(note), &two};
    load_list(&one);
    UNTIL(A.pending->len == 2);
    CHECK(gtk_widget_get_sensitive(A.send) && gtk_widget_get_visible(A.files_row) && ((pending *)A.pending->pdata[1])->image && ((pending *)A.pending->pdata[1])->file.kind == ATTACH_IMAGE);
    load(dir, NULL);
    UNTIL(strstr(gtk_label_get_text(GTK_LABEL(A.error)), "folders"));
    on_drop_file(NULL, A.pending->pdata[0]);
    CHECK(A.pending->len == 1);

    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(A.input)), "look", -1);
    send_message();                            /* no server on this port: it ends with an error, and is saved */
    CHECK(!A.pending->len && A.working == A.now && !strcmp(gtk_button_get_label(GTK_BUTTON(A.send)), "Stop"));
    text = ui_text(A.input);
    CHECK(!*text);
    UNTIL(!A.working);
    settle_down();
    const char *file = chat_file(A.now);
    CHECK(file && seek(A.side, GTK_TYPE_LABEL, "look") && seek(A.now->log, GTK_TYPE_PICTURE, NULL));
    char *kept = g_strdup(file);
    CHECK(open_folder(dir));
    open_chat(kept);
    settle_down();
    CHECK(same(chat_file(A.now), kept) && seek(A.now->log, GTK_TYPE_LABEL, "look") && seek(A.now->log, GTK_TYPE_PICTURE, NULL));
    g_object_unref(one.data); g_object_unref(two.data); g_object_unref(p);
    g_free(kept); g_free(text); g_free(note); g_free(image);
}
static void editing(void) {
    g_action_group_activate_action(G_ACTION_GROUP(A.gtk), "harnesses", NULL);
    settle_down();
    GtkWidget *w = other_window("Harnesses");
    CHECK(w && gtk_widget_get_mapped(w) && seek(w, GTK_TYPE_LABEL, "Vector Drawing"));
    CHECK(!gtk_widget_get_sensitive(seek(w, GTK_TYPE_CHECK_BUTTON, "read"))); /* it is of the app */
    click(w, "New From This");
    GtkWidget *f = other_window("New harness from Files");
    CHECK(f);
    gtk_editable_set_text(GTK_EDITABLE(seek(f, GTK_TYPE_ENTRY, NULL)), "Mine");
    click(f, "Create");
    CHECK(!other_window("New harness from Files") && g_hash_table_contains(A.known, "mine") && seek(w, GTK_TYPE_LABEL, "Yours."));
    GtkWidget *bash = seek(w, GTK_TYPE_CHECK_BUTTON, "bash");
    CHECK(gtk_widget_get_sensitive(bash) && !gtk_check_button_get_active(GTK_CHECK_BUTTON(bash)));
    gtk_check_button_set_active(GTK_CHECK_BUTTON(bash), TRUE);
    settle_down();
    harness *h = harness_load("mine");
    CHECK(!h->problem && harness_find(h, "bash") && h->think == THINK_UNSET);
    harness_free(h);
    click(w, "Add Command");
    f = other_window("New command");
    CHECK(f);
    GtkWidget *name = seek(f, GTK_TYPE_ENTRY, NULL), *run = seek(f, GTK_TYPE_TEXT_VIEW, NULL);
    gtk_editable_set_text(GTK_EDITABLE(name), "count");
    gtk_editable_set_text(GTK_EDITABLE(seek(gtk_widget_get_next_sibling(gtk_widget_get_next_sibling(name)), GTK_TYPE_ENTRY, NULL)), "Count the lines.");
    gtk_text_buffer_set_text(gtk_text_view_get_buffer(GTK_TEXT_VIEW(run)), "wc -l \"$path\"", -1);
    click(f, "Add");
    h = harness_load("mine");
    CHECK(harness_find(h, "count") && harness_find(h, "count")->ask && seek(w, GTK_TYPE_CHECK_BUTTON, "count"));
    harness_free(h);
    GtkWidget *title = seek(w, GTK_TYPE_ENTRY, NULL);
    gtk_editable_set_text(GTK_EDITABLE(title), "Renamed");
    UNTIL(same(((char **)g_hash_table_lookup(A.known, "mine"))[0], "Renamed"));
    take_harness("mine");
    gtk_window_close(GTK_WINDOW(w));
    settle_down();
    CHECK(!gtk_widget_get_mapped(w));
}
static void run_all(GApplication *g, gpointer data) {
    const char *dir = data;
    static const char *const shapes[][2] = {{"folder", "folder-symbolic"}, {"nothing.like.this", "application-x-executable-symbolic"}};
    (void)g;
    prepare("/nowhere", "harnesses");
    add_actions();
    build_window();
    for (size_t i = 0; i < G_N_ELEMENTS(shapes); i++) CHECK(!strcmp(ui_icon(shapes[i][0]), shapes[i][1]));
    CHECK(open_folder(dir) && !open_folder("/no/such/folder"));
    markup();
    talking(dir);
    attaching(dir);
    editing();
    put_int("think", THINK_LOW);
    CHECK(level() == THINK_LOW && g_file_test(A.settings_file, G_FILE_TEST_EXISTS));
    fill_models(NULL, NULL);
    CHECK(g_menu_model_get_n_items(G_MENU_MODEL(A.models)) == 1);
    settle_down();
    puts("ok window");
    g_application_quit(G_APPLICATION(A.gtk));
}
int main(void) {
    char *dir = g_dir_make_tmp("ds4-gui-XXXXXX", NULL), *project = g_build_filename(dir, "project", NULL);
    g_setenv("XDG_DATA_HOME", dir, TRUE);
    g_setenv("XDG_CONFIG_HOME", dir, TRUE);
    g_setenv("XDG_STATE_HOME", dir, TRUE);
    g_setenv("HOME", dir, TRUE);               /* no ds4 to find */
    g_setenv("DS4_PORT", "1", TRUE);
    g_mkdir(project, 0700);
    A.gtk = gtk_application_new(NULL, G_APPLICATION_NON_UNIQUE);
    g_signal_connect(A.gtk, "activate", G_CALLBACK(run_all), project);
    g_signal_connect(A.gtk, "shutdown", G_CALLBACK(on_shutdown), NULL);
    int status = g_application_run(G_APPLICATION(A.gtk), 0, NULL);
    GFile *f = g_file_new_for_path(dir);
    char *cmd = g_strdup_printf("rm -rf '%s'", dir);
    if (system(cmd)) status = 1;
    g_free(cmd); g_object_unref(f); g_free(project); g_free(dir);
    return status;
}
