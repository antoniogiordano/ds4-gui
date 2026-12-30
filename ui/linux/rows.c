/* The pieces of the window, and the rows of a chat. */
#include "ui.h"
#include <math.h>
#include <string.h>
#include "../../core/md.h"

/* ---- Pieces ---- */

static void css(GtkWidget *w, const char *names) {
    char **all = g_strsplit(names ? names : "", " ", -1);
    for (char **c = all; *c; c++) if (**c) gtk_widget_add_css_class(w, *c);
    g_strfreev(all);
}
GtkWidget *ui_label(const char *s, const char *names) {
    GtkWidget *l = gtk_label_new(s);
    gtk_label_set_wrap(GTK_LABEL(l), TRUE);
    gtk_label_set_wrap_mode(GTK_LABEL(l), PANGO_WRAP_WORD_CHAR);
    gtk_label_set_selectable(GTK_LABEL(l), TRUE);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    css(l, names);
    return l;
}
GtkWidget *ui_line(const char *s, const char *names) {
    GtkWidget *l = gtk_label_new(s);
    gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_END);
    gtk_label_set_single_line_mode(GTK_LABEL(l), TRUE);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    css(l, names);
    return l;
}
GtkWidget *ui_button(const char *text, GCallback fn, void *data) {
    GtkWidget *b = gtk_button_new_with_label(text);
    if (fn) g_signal_connect(b, "clicked", fn, data);
    return b;
}
static void name_it(GtkWidget *w, const char *about) {
    gtk_widget_set_tooltip_text(w, about);
    gtk_accessible_update_property(GTK_ACCESSIBLE(w), GTK_ACCESSIBLE_PROPERTY_LABEL, about, -1);
}
GtkWidget *ui_icon_button(const char *icon, const char *about, GCallback fn, void *data) {
    GtkWidget *b = gtk_button_new_from_icon_name(icon);
    gtk_button_set_has_frame(GTK_BUTTON(b), FALSE);
    name_it(b, about);
    if (fn) g_signal_connect(b, "clicked", fn, data);
    return b;
}
GtkWidget *ui_box(GtkOrientation o, int gap, ...) {
    GtkWidget *b = gtk_box_new(o, gap), *w;
    va_list ap;
    va_start(ap, gap);
    while ((w = va_arg(ap, GtkWidget *))) gtk_box_append(GTK_BOX(b), w);
    va_end(ap);
    return b;
}
GtkWidget *ui_code(const char *names) {
    GtkWidget *s = gtk_scrolled_window_new(), *l = ui_label("", "code");
    gtk_label_set_wrap_mode(GTK_LABEL(l), PANGO_WRAP_CHAR);
    gtk_label_set_yalign(GTK_LABEL(l), 0);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(s), GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(s), TRUE);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(s), 280);
    gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(s), l);
    g_object_set_data(G_OBJECT(s), "text", l);
    css(s, "codebox");
    css(s, names);
    return s;
}
void ui_code_set(GtkWidget *code, const char *s) {
    GtkLabel *l = g_object_get_data(G_OBJECT(code), "text");
    if (strcmp(gtk_label_get_text(l), s ? s : "")) gtk_label_set_text(l, s ? s : "");
}
void ui_clear(GtkWidget *box) {
    for (GtkWidget *w; (w = gtk_widget_get_first_child(box));)
        if (GTK_IS_LIST_BOX(box)) gtk_list_box_remove(GTK_LIST_BOX(box), w);
        else gtk_box_remove(GTK_BOX(box), w);
}
char *ui_text(GtkWidget *view) {
    GtkTextIter a, z;
    GtkTextBuffer *b = gtk_text_view_get_buffer(GTK_TEXT_VIEW(view));
    gtk_text_buffer_get_bounds(b, &a, &z);
    return gtk_text_buffer_get_text(b, &a, &z, FALSE);
}
bool ui_blank(const char *s) { return !s || !s[strspn(s, " \t\r\n")]; }

/* All of a small window, at least 780 when there is room, then 70% of it: lines stay readable in full screen. */
static int reading_width(int all) {
    int w = MAX(780, all * 7 / 10);
    return MAX(1, MIN(MIN(w, 1300), all - 32));
}
static GtkSizeRequestMode clamp_mode(GtkWidget *w) { (void)w; return GTK_SIZE_REQUEST_HEIGHT_FOR_WIDTH; }
static void clamp_measure(GtkWidget *w, GtkOrientation o, int size, int *min, int *nat, int *min_base, int *nat_base) {
    GtkWidget *c = gtk_widget_get_first_child(w);
    *min = *nat = 0;
    *min_base = *nat_base = -1;
    if (!c) return;
    if (o == GTK_ORIENTATION_HORIZONTAL) { gtk_widget_measure(c, o, -1, min, nat, NULL, NULL); *min += 32; *nat += 32; }
    else {
        int least;
        gtk_widget_measure(c, GTK_ORIENTATION_HORIZONTAL, -1, &least, NULL, NULL, NULL);
        gtk_widget_measure(c, o, size < 0 ? -1 : MAX(least, reading_width(size)), min, nat, NULL, NULL);
    }
}
static void clamp_allocate(GtkWidget *w, int width, int height, int baseline) {
    GtkWidget *c = gtk_widget_get_first_child(w);
    int least;
    if (!c) return;
    gtk_widget_measure(c, GTK_ORIENTATION_HORIZONTAL, -1, &least, NULL, NULL, NULL);
    int inner = MAX(least, reading_width(width));
    gtk_widget_allocate(c, inner, height, baseline, gsk_transform_translate(NULL, &GRAPHENE_POINT_INIT((float)(MAX(0, width - inner) / 2), 0)));
}
GtkWidget *ui_clamp(GtkWidget *child) {
    GtkWidget *b = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_box_append(GTK_BOX(b), child);
    gtk_widget_set_layout_manager(b, gtk_custom_layout_new(clamp_mode, clamp_measure, clamp_allocate));
    return b;
}

GdkTexture *ui_texture(const attachment *f, int side) {
    if (f->kind != ATTACH_IMAGE) return NULL;
    GdkPixbufLoader *l = gdk_pixbuf_loader_new();
    GdkTexture *t = NULL;
    bool ok = gdk_pixbuf_loader_write(l, (const guchar *)f->data, f->len, NULL);
    ok = gdk_pixbuf_loader_close(l, NULL) && ok;
    GdkPixbuf *p = ok ? gdk_pixbuf_loader_get_pixbuf(l) : NULL;
    if (p) {
        int w = gdk_pixbuf_get_width(p), h = gdk_pixbuf_get_height(p), most = MAX(w, h);
        GdkPixbuf *small = most > side ? gdk_pixbuf_scale_simple(p, MAX(1, w * side / most), MAX(1, h * side / most), GDK_INTERP_BILINEAR) : g_object_ref(p);
        G_GNUC_BEGIN_IGNORE_DEPRECATIONS
        t = gdk_texture_new_for_pixbuf(small);
        G_GNUC_END_IGNORE_DEPRECATIONS
        g_object_unref(small);
    }
    g_object_unref(l);
    return t;
}
GtkWidget *ui_picture(const char *name, GdkTexture *image) {
    if (!image) {
        GtkWidget *l = ui_line(name, "dim small"), *b = ui_box(GTK_ORIENTATION_HORIZONTAL, 5, gtk_image_new_from_icon_name("text-x-generic-symbolic"), l, NULL);
        gtk_label_set_max_width_chars(GTK_LABEL(l), 30);
        gtk_label_set_ellipsize(GTK_LABEL(l), PANGO_ELLIPSIZE_MIDDLE);
        gtk_widget_set_tooltip_text(b, name);
        return b;
    }
    GtkWidget *p = gtk_picture_new_for_paintable(GDK_PAINTABLE(image));
    gtk_picture_set_content_fit(GTK_PICTURE(p), GTK_CONTENT_FIT_SCALE_DOWN);
    gtk_picture_set_alternative_text(GTK_PICTURE(p), name);
    gtk_widget_set_halign(p, GTK_ALIGN_START);
    gtk_widget_set_tooltip_text(p, name);
    return p;
}

/* While the model works: a dwarf star and its 4 planets, on a tilted orbit. */
static void draw_star(GtkDrawingArea *area, cairo_t *g, int w, int h, gpointer data) {
    (void)data;
    double turn = (double)(g_get_monotonic_time() % 2400000) / 2400000, beat = 1 + 0.15 * sin(turn * 2 * G_PI);
    GdkRGBA ink;
    gtk_widget_get_color(GTK_WIDGET(area), &ink);
    for (int front = 0; front < 2; front++) {  /* those behind, the star, those in front */
        if (front) {
            cairo_set_source_rgba(g, 1, 0.58, 0, 0.3);
            cairo_arc(g, w / 2.0, h / 2.0, 6.5 * beat, 0, 2 * G_PI);
            cairo_fill(g);
            cairo_set_source_rgb(g, 1, 0.58, 0);
            cairo_arc(g, w / 2.0, h / 2.0, 4 * beat, 0, 2 * G_PI);
            cairo_fill(g);
        }
        for (int i = 0; i < 4; i++) {
            double a = (turn + i / 4.0) * 2 * G_PI, x = 13 * cos(a), y = 5 * sin(a), near = sin(a), tilt = 0.35;
            if ((near > 0) != (front > 0)) continue;
            cairo_set_source_rgba(g, ink.red, ink.green, ink.blue, 0.6);
            cairo_arc(g, w / 2.0 + x * cos(tilt) - y * sin(tilt), h / 2.0 + x * sin(tilt) + y * cos(tilt), 2 + 0.7 * near, 0, 2 * G_PI);
            cairo_fill(g);
        }
    }
}
static gboolean turn_star(GtkWidget *w, GdkFrameClock *clock, gpointer data) {
    gint64 *last = data, now = gdk_frame_clock_get_frame_time(clock);
    if (now - *last >= 50000) { *last = now; gtk_widget_queue_draw(w); } /* 20 a second: the model needs the rest */
    return G_SOURCE_CONTINUE;
}
static void star_seen(GtkWidget *w, gpointer data) {
    gboolean moves = TRUE;
    (void)data;
    g_object_get(gtk_widget_get_settings(w), "gtk-enable-animations", &moves, NULL);
    if (moves) g_object_set_data(G_OBJECT(w), "tick", GUINT_TO_POINTER(gtk_widget_add_tick_callback(w, turn_star, g_new0(gint64, 1), g_free)));
}
static void star_gone(GtkWidget *w, gpointer data) {
    guint tick = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(w), "tick"));
    (void)data;
    if (tick) gtk_widget_remove_tick_callback(w, tick);
    g_object_set_data(G_OBJECT(w), "tick", NULL);
}
GtkWidget *ui_star(void) {
    GtkWidget *w = gtk_drawing_area_new();
    gtk_drawing_area_set_content_width(GTK_DRAWING_AREA(w), 34);
    gtk_drawing_area_set_content_height(GTK_DRAWING_AREA(w), 24);
    gtk_drawing_area_set_draw_func(GTK_DRAWING_AREA(w), draw_star, NULL, NULL);
    g_signal_connect(w, "map", G_CALLBACK(star_seen), NULL);
    g_signal_connect(w, "unmap", G_CALLBACK(star_gone), NULL);
    return w;
}

/* harness.json names the icons of macOS; here the ones every GTK theme has. */
const char *ui_icon(const char *name) {
    static const char *const same[][2] = {
        {"folder", "folder-symbolic"}, {"chevron.left.forwardslash.chevron.right", "utilities-terminal-symbolic"}, {"terminal", "utilities-terminal-symbolic"},
        {"cube", "package-x-generic-symbolic"}, {"org.blenderfoundation.blender", "applications-graphics-symbolic"}, {"scribble.variable", "document-edit-symbolic"},
        {"exclamationmark.triangle", "dialog-warning-symbolic"}};
    for (size_t i = 0; name && i < G_N_ELEMENTS(same); i++) if (!strcmp(name, same[i][0])) return same[i][1];
    GdkDisplay *d = gdk_display_get_default();
    return name && *name && d && gtk_icon_theme_has_icon(gtk_icon_theme_get_for_display(d), name) ? name : "application-x-executable-symbolic";
}

/* ---- Events ---- */

ui_event *ui_event_copy(const agent_event *e, void *chat) {
    ui_event *c = g_new0(ui_event, 1);
    *c = (ui_event){.type = e->type, .number = e->id, .kind = e->kind, .field = e->field, .status = e->status, .multiple = e->multiple, .busy = e->busy, .tokens = e->tokens, .chat = chat,
        .text = g_strdup(e->text), .name = g_strdup(e->name ? e->name : ""), .title = g_strdup(e->title ? e->title : ""), .detail = g_strdup(e->detail),
        .old_text = g_strdup(e->old_text), .new_text = g_strdup(e->new_text), .output = g_strdup(e->output)};
    c->options = g_new0(char *, e->option_count + 1);
    for (size_t i = 0; i < e->option_count; i++) c->options[i] = g_strdup(e->options[i]);
    c->files = g_new0(ui_file, e->file_count + 1);
    c->file_count = e->file_count;
    for (size_t i = 0; i < e->file_count; i++) c->files[i] = (ui_file){g_strdup(e->files[i].name), ui_texture(&e->files[i], e->kind == ITEM_TOOL ? 420 : 300)};
    return c;
}
void ui_event_free(ui_event *e) {
    char *all[] = {e->text, e->name, e->title, e->detail, e->old_text, e->new_text, e->output};
    for (size_t i = 0; i < G_N_ELEMENTS(all); i++) g_free(all[i]);
    for (size_t i = 0; i < e->file_count; i++) { g_free(e->files[i].name); g_clear_object(&e->files[i].image); }
    g_free(e->files);
    g_strfreev(e->options);
    g_free(e);
}

/* ---- A reply ---- */

typedef struct { row r; GtkWidget *fold, *thinking, *body; GString *text, *think; bool chosen, mine; } reply;

static void fold(reply *a, bool open) { a->mine = true; gtk_expander_set_expanded(GTK_EXPANDER(a->fold), open); a->mine = false; }
static void on_fold(GtkExpander *e, GParamSpec *p, reply *a) { (void)e; (void)p; if (!a->mine) a->chosen = true; }
static void place(reply *a, int at, const char *s, bool code) {
    GtkWidget *w = gtk_widget_get_first_child(a->body);
    while (w && at--) w = gtk_widget_get_next_sibling(w);
    if (w && GTK_IS_LABEL(w) == code) {        /* what follows changes too */
        for (GtkWidget *next; w; w = next) { next = gtk_widget_get_next_sibling(w); gtk_box_remove(GTK_BOX(a->body), w); }
    }
    if (!w) gtk_box_append(GTK_BOX(a->body), w = code ? ui_code(NULL) : ui_label("", NULL));
    if (code) ui_code_set(w, s);
    else if (strcmp(gtk_label_get_label(GTK_LABEL(w)), s)) gtk_label_set_markup(GTK_LABEL(w), s);
}
static void flush_text(reply *a, GString *run, int *n) {
    while (run->len && run->str[run->len - 1] == '\n') g_string_truncate(run, run->len - 1);
    if (run->len) place(a, (*n)++, run->str, false);
    g_string_truncate(run, 0);
}
static void render(reply *a) {
    const char *p = a->text->str;
    md_block b;
    int n = 0;
    GString *run = g_string_new(NULL);
    while (md_next(&p, &b)) {
        if (b.type == MD_CODE) {
            char *s = g_strndup(b.start, b.len);
            flush_text(a, run, &n);
            place(a, n++, s, true);
            g_free(s);
            continue;
        }
        if (!run->len && !b.len) continue;
        if (run->len) g_string_append_c(run, '\n');
        char *s = b.type == MD_TABLE ? g_markup_escape_text(b.start, (gssize)b.len) : md_markup(b.start, b.len);
        if (b.type == MD_TABLE) g_string_append_printf(run, "<tt>%s</tt>", s);
        else if (b.type == MD_HEADING) g_string_append_printf(run, "<span size=\"115%%\" weight=\"bold\">%s</span>", s);
        else { if (b.type == MD_BULLET) g_string_append(run, "•  "); g_string_append(run, s); }
        if (b.type == MD_TABLE) g_free(s); else free(s);
    }
    flush_text(a, run, &n);
    g_string_free(run, TRUE);
}
static void reply_append(row *r, const char *s, append_field f) {
    reply *a = (reply *)r;
    if (f == FIELD_REASONING) {
        g_string_append(a->think, s);
        gtk_label_set_text(GTK_LABEL(a->thinking), a->think->str);
        gtk_widget_set_visible(a->fold, TRUE);
    } else if (f == FIELD_TEXT) {
        g_string_append(a->text, s);
        render(a);
    }
    if (!a->chosen) fold(a, a->think->len && !a->text->len); /* open while thinking, folded once the answer starts */
}
static void reply_settle(row *r) { reply *a = (reply *)r; if (!a->chosen) fold(a, false); }
static void reply_end(row *r) { reply *a = (reply *)r; g_string_free(a->text, TRUE); g_string_free(a->think, TRUE); }
static row *reply_new(void) {
    reply *a = g_new0(reply, 1);
    a->text = g_string_new(NULL);
    a->think = g_string_new(NULL);
    a->fold = gtk_expander_new("Reasoning");
    a->thinking = ui_label("", "dim small");
    a->body = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_expander_set_child(GTK_EXPANDER(a->fold), a->thinking);
    gtk_widget_add_css_class(a->fold, "small");
    gtk_widget_set_visible(a->fold, FALSE);
    g_signal_connect(a->fold, "notify::expanded", G_CALLBACK(on_fold), a);
    a->r = (row){.view = ui_box(GTK_ORIENTATION_VERTICAL, 6, a->fold, a->body, NULL), .append = reply_append, .settle = reply_settle, .end = reply_end};
    return &a->r;
}

/* ---- A tool ---- */

typedef struct {
    row r;
    GtkWidget *arrow, *name, *title, *state, *body, *detail, *old_text, *new_text, *output, *pictures, *ask, *question, *yes, *no;
    GString *draft;
    bool chosen;
} tool;

static void tool_open(tool *t, bool open) {
    gtk_widget_set_visible(t->body, open);
    gtk_button_set_icon_name(GTK_BUTTON(t->arrow), open ? "pan-down-symbolic" : "pan-end-symbolic");
}
static void on_arrow(GtkButton *b, tool *t) { (void)b; t->chosen = true; tool_open(t, !gtk_widget_get_visible(t->body)); }
static void on_verdict(GtkButton *b, tool *t) {
    gtk_widget_set_sensitive(t->ask, FALSE);
    if (*t->r.agent) agent_answer(*t->r.agent, t->r.number, GTK_WIDGET(b) == t->yes);
}
static void fill(GtkWidget *code, const char *s) { gtk_widget_set_visible(code, s && *s); ui_code_set(code, s); }
static void tool_append(row *r, const char *s, append_field f) {
    tool *t = (tool *)r;
    if (f != FIELD_DRAFT) return;
    g_string_append(t->draft, s);
    fill(t->detail, t->draft->str);
}
static void tone(GtkWidget *w, const char *name, bool on) { if (on) gtk_widget_add_css_class(w, name); else gtk_widget_remove_css_class(w, name); }
static void tool_update(row *r, const ui_event *e) {
    static const char *const names[] = {"writing", "waiting for your ok", "running", "done", "error", "denied"};
    tool *t = (tool *)r;
    bool waiting = e->status == TOOL_WAITING;
    g_free(r->running);
    r->running = e->status == TOOL_RUNNING ? g_strdup_printf("%s %s", e->name, e->title) : NULL;
    r->waiting = waiting;
    gtk_label_set_text(GTK_LABEL(t->name), e->name);
    gtk_label_set_text(GTK_LABEL(t->title), e->title);
    gtk_label_set_text(GTK_LABEL(t->state), names[e->status]);
    tone(t->state, "bad", e->status == TOOL_FAILED || e->status == TOOL_DENIED);
    tone(t->state, "accent", waiting);
    tone(r->view, "waiting", waiting);
    fill(t->detail, e->status == TOOL_DRAFTING ? t->draft->str : e->detail);
    fill(t->old_text, e->old_text);
    fill(t->new_text, e->new_text);
    fill(t->output, e->output);
    if (!gtk_widget_get_first_child(t->pictures))
        for (size_t i = 0; i < e->file_count; i++) if (e->files[i].image) gtk_box_append(GTK_BOX(t->pictures), ui_picture("Model", e->files[i].image));
    gtk_widget_set_visible(t->pictures, gtk_widget_get_first_child(t->pictures) != NULL);
    char *q = !strcmp(e->name, "bash") ? g_strdup("Run this command? It gets the permissions of your user.")
        : !strcmp(e->name, "write") || !strcmp(e->name, "edit") ? g_strdup("Change this file?") : g_strdup_printf("Use %s? It gets the permissions of your user.", e->name);
    gtk_label_set_text(GTK_LABEL(t->question), q);
    g_free(q);
    gtk_widget_set_visible(t->ask, waiting);
    if (waiting) tool_open(t, true);           /* never ask about hidden content */
    else if (!t->chosen) tool_open(t, e->status == TOOL_DRAFTING || e->status == TOOL_FAILED);
}
static void tool_end(row *r) { g_string_free(((tool *)r)->draft, TRUE); }
static row *tool_new(void) {
    tool *t = g_new0(tool, 1);
    t->draft = g_string_new(NULL);
    t->arrow = ui_icon_button("pan-end-symbolic", "Show details", G_CALLBACK(on_arrow), t);
    t->name = ui_line("", "strong");
    gtk_label_set_ellipsize(GTK_LABEL(t->name), PANGO_ELLIPSIZE_NONE);
    t->title = ui_line("", "code");
    gtk_widget_set_hexpand(t->title, TRUE);
    t->state = ui_line("", "dim small");
    gtk_label_set_ellipsize(GTK_LABEL(t->state), PANGO_ELLIPSIZE_NONE);
    t->detail = ui_code(NULL);
    t->old_text = ui_code("old");
    t->new_text = ui_code("new");
    t->output = ui_code(NULL);
    t->body = ui_box(GTK_ORIENTATION_VERTICAL, 6, t->detail, t->old_text, t->new_text, t->output, NULL);
    t->pictures = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    t->question = ui_label("", NULL);
    gtk_widget_set_hexpand(t->question, TRUE);
    /* No default button: Return in the message box must never approve a command. */
    t->no = ui_button("Deny", G_CALLBACK(on_verdict), t);
    t->yes = ui_button("Allow", G_CALLBACK(on_verdict), t);
    gtk_widget_add_css_class(t->yes, "suggested-action");
    gtk_widget_set_valign(t->no, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(t->yes, GTK_ALIGN_CENTER);
    t->ask = ui_box(GTK_ORIENTATION_HORIZONTAL, 8, t->question, t->no, t->yes, NULL);
    GtkWidget *head = ui_box(GTK_ORIENTATION_HORIZONTAL, 8, t->arrow, t->name, t->title, t->state, NULL);
    t->r = (row){.view = ui_box(GTK_ORIENTATION_VERTICAL, 8, head, t->body, t->pictures, t->ask, NULL), .append = tool_append, .update = tool_update, .end = tool_end};
    gtk_widget_add_css_class(t->r.view, "card");
    return &t->r;
}

/* ---- A question from the model: options to pick, always with room for another answer ---- */

typedef struct { row r; GtkWidget *question, *choices, *said, *own, *other, *ok, *leave, *buttons; GPtrArray *picks; } ask;

static char *own_words(ask *q) { return g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(q->other)))); }
static bool on(GtkWidget *b) { return gtk_check_button_get_active(GTK_CHECK_BUTTON(b)); }
static void ask_check(ask *q) {
    bool any = false;
    if (!q->own) return;
    if (on(q->own)) { char *s = own_words(q); any = *s; g_free(s); }
    else for (guint i = 0; i < q->picks->len; i++) any |= on(q->picks->pdata[i]);
    gtk_widget_set_sensitive(q->ok, q->r.asking && any);
}
static void on_pick(GtkCheckButton *b, ask *q) {
    if (GTK_WIDGET(b) == q->own && on(q->own) && !gtk_widget_has_focus(q->other)) gtk_widget_grab_focus(q->other);
    ask_check(q);
}
static void on_other(GtkEditable *e, ask *q) {
    char *s = own_words(q);
    (void)e;
    if (*s) gtk_check_button_set_active(GTK_CHECK_BUTTON(q->own), TRUE);
    g_free(s);
    ask_check(q);
}
static void ask_close(ask *q) { q->r.asking = false; gtk_widget_set_sensitive(q->choices, FALSE); gtk_widget_set_sensitive(q->buttons, FALSE); }
static void on_reply(GtkWidget *w, ask *q) {
    unsigned picked = 0;
    (void)w;
    if (!gtk_widget_get_sensitive(q->ok)) return;
    for (guint i = 0; i < q->picks->len && i < 32; i++) if (on(q->picks->pdata[i])) picked |= 1u << i;
    char *other = on(q->own) ? own_words(q) : NULL;
    ask_close(q);
    if (*q->r.agent) agent_choose(*q->r.agent, q->r.number, picked, other);
    g_free(other);
}
static void on_leave(GtkButton *b, ask *q) { (void)b; ask_close(q); if (*q->r.agent) agent_answer(*q->r.agent, q->r.number, false); }
static GtkWidget *pick(ask *q, const char *text, bool multiple) {
    GtkWidget *b = gtk_check_button_new(), *l = gtk_label_new(text);
    gtk_label_set_wrap(GTK_LABEL(l), TRUE);
    gtk_label_set_xalign(GTK_LABEL(l), 0);
    gtk_check_button_set_child(GTK_CHECK_BUTTON(b), l);
    if (!multiple && q->picks->len) gtk_check_button_set_group(GTK_CHECK_BUTTON(b), q->picks->pdata[0]);
    g_signal_connect(b, "toggled", G_CALLBACK(on_pick), q);
    return b;
}
static void ask_show(ask *q, const ui_event *e) {
    for (char **o = e->options; *o; o++) {
        GtkWidget *b = pick(q, *o, e->multiple);
        g_ptr_array_add(q->picks, b);
        gtk_box_append(GTK_BOX(q->choices), b);
    }
    q->own = pick(q, "Other:", e->multiple);
    q->other = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(q->other), "Write your answer");
    gtk_widget_set_hexpand(q->other, TRUE);
    g_signal_connect(q->other, "changed", G_CALLBACK(on_other), q);
    g_signal_connect(q->other, "activate", G_CALLBACK(on_reply), q);
    gtk_box_append(GTK_BOX(q->choices), ui_box(GTK_ORIENTATION_HORIZONTAL, 6, q->own, q->other, NULL));
}
static void ask_update(row *r, const ui_event *e) {
    ask *q = (ask *)r;
    r->asking = e->status == TOOL_WAITING;
    gtk_label_set_text(GTK_LABEL(q->question), *e->title ? e->title : "Writing a question…");
    if (r->asking && !q->own) ask_show(q, e);
    gtk_widget_set_visible(q->choices, r->asking);
    gtk_widget_set_visible(q->buttons, r->asking);
    GString *s = g_string_new(e->output);      /* written for the model: say it to the user */
    if (g_str_has_prefix(s->str, "The user leaves")) g_string_assign(s, "You left the choice to the model.");
    g_string_replace(s, "The user chose: ", "You chose: ", 0);
    g_string_replace(s, "The user wrote: ", "You wrote: ", 0);
    gtk_label_set_text(GTK_LABEL(q->said), s->str);
    gtk_widget_set_visible(q->said, s->len > 0);
    g_string_free(s, TRUE);
    tone(r->view, "waiting", r->asking);
    ask_check(q);
}
static void ask_end(row *r) { g_ptr_array_free(((ask *)r)->picks, TRUE); }
static row *ask_new(void) {
    ask *q = g_new0(ask, 1);
    q->picks = g_ptr_array_new();
    q->question = ui_label("", "strong");
    q->choices = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    q->said = ui_label("", "dim");
    q->ok = ui_button("Answer", G_CALLBACK(on_reply), q);
    gtk_widget_add_css_class(q->ok, "suggested-action");
    q->leave = ui_button("You Decide", G_CALLBACK(on_leave), q);
    gtk_widget_set_tooltip_text(q->leave, "Leave the choice to the model");
    q->buttons = ui_box(GTK_ORIENTATION_HORIZONTAL, 8, q->ok, q->leave, NULL);
    q->r = (row){.view = ui_box(GTK_ORIENTATION_VERTICAL, 10, q->question, q->choices, q->said, q->buttons, NULL), .update = ask_update, .end = ask_end};
    gtk_widget_add_css_class(q->r.view, "card");
    return &q->r;
}

/* ---- The others ---- */

static row *message_new(const ui_event *e) {
    row *r = g_new0(row, 1);
    if (e->kind == ITEM_NOTE || e->kind == ITEM_ERROR) { r->view = ui_label(e->text, e->kind == ITEM_ERROR ? "bad" : "dim"); return r; }
    GtkWidget *in = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    for (size_t i = 0; i < e->file_count; i++) gtk_box_append(GTK_BOX(in), ui_picture(e->files[i].name, e->files[i].image));
    if (e->text && *e->text) {
        GtkWidget *l = ui_label(e->text, NULL);
        gtk_label_set_max_width_chars(GTK_LABEL(l), 90);
        gtk_label_set_natural_wrap_mode(GTK_LABEL(l), GTK_NATURAL_WRAP_WORD);
        gtk_box_append(GTK_BOX(in), l);
    }
    gtk_widget_add_css_class(in, "card");
    gtk_widget_set_halign(in, GTK_ALIGN_END);  /* a bubble on the right */
    gtk_widget_set_margin_start(in, 60);
    r->view = in;
    return r;
}
row *row_new(const ui_event *e, agent **a) {
    row *r = e->kind == ITEM_ASSISTANT ? reply_new() : e->kind != ITEM_TOOL ? message_new(e) : !strcmp(e->name, "ask") ? ask_new() : tool_new();
    r->agent = a;
    r->number = e->number;
    return r;
}
void row_free(row *r) {
    if (r->end) r->end(r);
    g_free(r->running);
    g_free(r);
}
