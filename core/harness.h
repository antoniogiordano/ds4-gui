/* A harness is what turns the model into an agent for one job: instructions,
 * tools and MCP servers. It is a folder with harness.json and prompt.md, and it
 * can extend another one: it gets all of it, then adds or removes.
 *
 * Some come with the app. The user's are in a folder of their own, and one with
 * the same id as one of the app takes its place, also for those that extend it. */
#ifndef HARNESS_H
#define HARNESS_H
#include <stdatomic.h>
#include "attach.h"
#include "util.h"

void harness_dirs(const char *shipped, const char *mine); /* once, before anything else */

/* ---- What a harness can do, once put together ---- */
typedef enum { THINK_UNSET = -1, THINK_OFF, THINK_LOW, THINK_HIGH } think_level;
typedef enum { TOOL_NATIVE, TOOL_COMMAND, TOOL_SERVER } tool_kind; /* in tools.c; a shell command; from an MCP server */
typedef struct {
    tool_kind kind;
    char *name, *description;
    char *json;                                /* for the request; NULL while its server has not answered */
    char *command;                             /* the command, or the one that starts the server */
    bool pictures;                             /* its server gets the last picture of the user */
    bool ask;                                  /* wait for the user before running it */
    char *from;                                /* name of the harness that adds it */
    char *folder;                              /* and its folder, for commands: $HARNESS */
} harness_tool;
typedef struct {
    char *id, *name, *icon, *welcome;
    char *inherited, *prompt;                  /* what comes from the ones it extends; all of it, with {folder} */
    think_level think;                         /* THINK_UNSET: as in the settings */
    char *problem;                             /* why it cannot be used, or NULL */
    harness_tool *tools;
    size_t tool_count;
    struct harness_server_link *servers;       /* the running MCP servers */
    size_t server_count;
} harness;
harness *harness_load(const char *id);         /* never NULL: see problem */
void harness_free(harness *h);                 /* stops its servers */
const harness_tool *harness_find(const harness *h, const char *name);
/* Starts the MCP servers that are not running, in folder. What goes wrong is
 * written in notes, one line each; those tools are left out. */
void harness_connect(harness *h, const char *folder, atomic_bool *stop, buf *notes);
void harness_tools_json(const harness *h, buf *out);
/* A tool that is not native. picture gets a PNG or JPEG, if the tool made one. */
bool harness_run(harness *h, const harness_tool *t, const char *folder, const json *args, const attachment *given, atomic_bool *stop, buf *text, buf *picture, char err[ERR_MAX]);

/* ---- The list ---- */
typedef struct { char *id, *name, *icon, *problem; bool shipped, mine; int depth; } harness_entry; /* depth: 0 extends nothing */
size_t harness_list(harness_entry **out);      /* each one followed by those that extend it */
void harness_list_free(harness_entry *e, size_t n);

/* ---- One harness as written on disk, to edit it ---- */
typedef struct { char *name, *description, *command; char **params; size_t param_count; bool ask; } harness_command; /* params: name, meaning, name... */
typedef struct { char *command; char **tools; size_t tool_count; bool ask, pictures; } harness_server;
typedef struct {
    char *folder;                              /* where it was read; NULL before it is saved */
    char *id, *name, *extends, *icon, *welcome, *prompt; /* extends: NULL for none; its own id: the one of the app */
    char *reasoning;                           /* off, low or high; NULL: inherited */
    char **tools, **without;                   /* native tools it adds; inherited tools it removes */
    size_t tool_count, without_count;
    harness_command *commands;
    size_t command_count;
    harness_server *servers;
    size_t server_count;
    bool shipped, mine;                        /* comes with the app; the user has their own */
} harness_file;
harness_file *harness_read(const char *id, char err[ERR_MAX]);
/* A new one, not saved yet, that extends id. With customize it takes its place instead. */
harness_file *harness_new(const char *id, const char *name, bool customize, char err[ERR_MAX]);
void harness_file_free(harness_file *f);
harness *harness_preview(const harness_file *f); /* as harness_load, before saving */
bool harness_save(harness_file *f, char err[ERR_MAX]); /* in the user's folder; refuses one that would not work */
void harness_folder(const char *id, char *out, size_t size); /* the user's, there or not */
void harness_set(char **field, const char *value);
void harness_switch_tool(harness_file *f, const char *tool, bool on);
void harness_put_command(harness_file *f, const char *old, const harness_command *c); /* old: the name it replaces, or NULL */
void harness_put_server(harness_file *f, const char *old, const harness_server *s);   /* old: the command it replaces; s NULL removes */
/* What an MCP server offers, as "name\tdescription" lines. home: the folder of its harness. */
bool harness_ask_server(const char *command, const char *home, const char *folder, atomic_bool *stop, buf *lines, char err[ERR_MAX]);
#endif
