/* What the model can do, by kind of session. File tools stay in the project
 * folder. bash does not: it has the user's own permissions, which is why it
 * always needs approval. Model scripts run locked in, see blender.h. */
#ifndef TOOLS_H
#define TOOLS_H
#include <stdatomic.h>
#include <sys/types.h>
#include "attach.h"
#include "util.h"

#define ASK_MAX 8                              /* options in a question */
typedef enum { MODE_CODE, MODE_3D, MODE_COUNT } agent_mode;
const char *mode_name(agent_mode m);
const char *mode_goal(agent_mode m);           /* the start of the system prompt, with %s for the folder */
const char *mode_tools(agent_mode m);          /* JSON array for the request */
bool tool_exists(agent_mode m, const char *name);
bool tool_needs_approval(const char *name);
/* "ask" is the one tool that is not run here: the agent waits for the user. */
/* Returns the text for the model; the caller frees it. A picture, when the
 * tool makes one, goes to image: attach_free it if it has data. given is the
 * last picture from the user, or NULL. */
char *tool_run(agent_mode m, const char *root, const char *name, const json *args, atomic_bool *stop, bool *ok, attachment *image, const attachment *given);
/* Runs argv in its own process group, so that ending it reaches its children.
 * Returns the wait status, or -1 with *why set when it was killed. */
long long now_ms(void);
pid_t tool_spawn(const char *cwd, char *const argv[], char *const env[], int in, int out, const char *errors, char err[ERR_MAX]); /* 0: failed */
void tool_kill(pid_t pid);                     /* with its children, and waits */
int tool_process(const char *cwd, char *const argv[], char *const env[], int timeout_ms, atomic_bool *stop, buf *out, const char **why);
/* Apps opened from Finder get a bare PATH: ask the login shell for the real one.
 * Slow the first time; safe from any thread. */
const char *tool_path(void);
#endif
