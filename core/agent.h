/* The agent: one conversation with the model, its tools and approvals.
 *
 * The interface calls the functions below and draws the events it receives.
 * Events arrive on any thread and their pointers die with the callback: copy
 * what is needed and return at once. Do not call agent_* from the callback. */
#ifndef AGENT_H
#define AGENT_H
#include "attach.h"
#include "tools.h"
#include "util.h"

typedef enum { EV_ITEM, EV_APPEND, EV_STATUS, EV_RESET } event_type;
typedef enum { ITEM_USER, ITEM_ASSISTANT, ITEM_TOOL, ITEM_NOTE, ITEM_ERROR } item_kind;
typedef enum { TOOL_DRAFTING, TOOL_WAITING, TOOL_RUNNING, TOOL_OK, TOOL_FAILED, TOOL_DENIED } tool_status;
typedef enum { FIELD_TEXT, FIELD_REASONING, FIELD_DRAFT } append_field;

typedef struct {
    event_type type;
    int id;                                    /* EV_ITEM with a known id replaces it */
    item_kind kind;
    const char *text;                          /* user, note, error; or the appended piece */
    append_field field;
    const attachment *files;                   /* user; the picture a tool made */
    size_t file_count;
    /* tool */
    tool_status status;
    const char *name, *title;                  /* bash, "npm test" */
    const char *detail;                        /* full command or new file; may be NULL */
    const char *old_text, *new_text;           /* edit; may be NULL */
    const char *output;                        /* may be NULL */
    const char *const *options;                /* "ask": title is the question, to answer with agent_choose */
    size_t option_count;
    bool multiple;
    /* status */
    bool busy;
    int tokens;
} agent_event;

typedef struct agent agent;
typedef void (*agent_event_fn)(void *ctx, const agent_event *e);

agent *agent_new(const char *folder, int port, agent_event_fn fn, void *ctx, char err[ERR_MAX]);
/* Goes on with a saved chat: its events come again, already finished. */
agent *agent_open(const char *file, int port, agent_event_fn fn, void *ctx, char err[ERR_MAX]);
/* Where to save the chat, from its first message on. Without it nothing is saved. */
void agent_save_in(agent *a, const char *dir);
const char *agent_file(const agent *a);        /* NULL until saved */
void agent_free(agent *a);                     /* stops and waits; no events afterwards */
const char *agent_root(const agent *a);
/* Takes ownership of the files only on success. */
bool agent_send(agent *a, const char *text, attachment *files, size_t count, char err[ERR_MAX]);
void agent_answer(agent *a, int tool_id, bool allow);
/* The answer to "ask": picked has a bit for each option, other is the user's own
 * text or NULL. agent_answer with false leaves the choice to the model. */
void agent_choose(agent *a, int tool_id, unsigned picked, const char *other);
void agent_stop(agent *a);
bool agent_reset(agent *a, char err[ERR_MAX]);
/* Reads the harness again from disk and starts a new conversation. */
bool agent_set_harness(agent *a, const char *id, char err[ERR_MAX]);
const harness *agent_harness(const agent *a);  /* never NULL; good until the next agent_set_harness or agent_free */
/* From the next message. The opening starts the first reply to each message:
 * its reasoning, or its text with THINK_OFF. */
typedef struct {
    think_level think;                         /* when the harness does not choose */
    const char *opening;
    bool vision;                               /* the model can see pictures */
    bool can_inject;                           /* also used to break loops in the reasoning */
    int context;                               /* tokens; 0 when unknown */
    bool auto_edit;                            /* write and edit without asking; takes effect at once */
} agent_options;
void agent_set_options(agent *a, const agent_options *o);
bool agent_busy(agent *a);
#endif
