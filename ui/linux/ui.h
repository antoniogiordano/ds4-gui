/* What the files of the GTK interface share. */
#ifndef UI_H
#define UI_H
#include <gtk/gtk.h>
#include "../../core/agent.h"
#include "../../core/harness.h"

/* ---- Pieces (rows.c) ---- */
GtkWidget *ui_label(const char *s, const char *css);      /* wraps, can be selected */
GtkWidget *ui_line(const char *s, const char *css);       /* one line, cut at the end */
GtkWidget *ui_button(const char *text, GCallback fn, void *data);
GtkWidget *ui_icon_button(const char *icon, const char *about, GCallback fn, void *data);
GtkWidget *ui_box(GtkOrientation o, int gap, ...) G_GNUC_NULL_TERMINATED;
GtkWidget *ui_code(const char *css);                      /* monospaced text that scrolls when it is long */
void ui_code_set(GtkWidget *code, const char *s);
GtkWidget *ui_clamp(GtkWidget *child);                    /* centered, and not too wide to read */
GtkWidget *ui_picture(const char *name, GdkTexture *image);
GdkTexture *ui_texture(const attachment *f, int side);    /* NULL unless a picture; from any thread */
GtkWidget *ui_star(void);                                 /* turns while it is visible */
const char *ui_icon(const char *name);                    /* the icon of a harness, by its name in harness.json */
void ui_clear(GtkWidget *box);
char *ui_text(GtkWidget *view);                           /* of a GtkTextView; the caller frees with g_free */
bool ui_blank(const char *s);

/* ---- The rows of a chat (rows.c) ---- */
typedef struct { char *name; GdkTexture *image; } ui_file;
typedef struct {                               /* a copy of an agent_event that can cross threads */
    event_type type;
    int number;
    item_kind kind;
    append_field field;
    tool_status status;
    char *text, *name, *title, *detail, *old_text, *new_text, *output;
    char **options;
    ui_file *files;
    size_t file_count;
    bool multiple, busy;
    int tokens;
    void *chat;
} ui_event;
ui_event *ui_event_copy(const agent_event *e, void *chat);
void ui_event_free(ui_event *e);

typedef struct row row;
struct row {
    GtkWidget *view;
    bool waiting, asking;                      /* for a permission, for an answer */
    char *running;                             /* "bash npm test" while it runs */
    agent **agent;                             /* of its chat: NULL once closed */
    int number;
    void (*append)(row *r, const char *s, append_field f);
    void (*update)(row *r, const ui_event *e);
    void (*settle)(row *r);                    /* something came after it */
    void (*end)(row *r);
};
row *row_new(const ui_event *e, agent **a);
void row_free(row *r);                         /* after its widget has left the window */

/* ---- The Harnesses window (harnesses.c) ---- */
void harnesses_show(GtkWindow *parent, const char *folder, const char *shipped, void (*changed)(void));
void harnesses_flush(void);                    /* saves what is still being typed */
#endif
