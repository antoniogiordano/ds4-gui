/* Finding, starting and stopping ds4-server. */
#ifndef SERVER_H
#define SERVER_H
#include <sys/types.h>
#include "util.h"

typedef struct { bool online, vision, inject; int context; char name[64]; } model_info; /* inject: can start the reply with our text */
bool server_probe(int port, model_info *m);
bool server_dir_valid(const char *dir);        /* ds4, built or only its source: the app has its own server */
typedef struct { char path[1024], name[256]; double size; bool linked; } model_file; /* linked: the one ds4flash.gguf leads to */
/* The models in dir and dir/gguf, by name; not vision encoders, draft models or pieces of a split file. */
int server_models(const char *dir, model_file *out, int max);
/* Runs program, or dir/ds4-server when NULL, inside dir. model NULL: the default, ds4flash.gguf. */
pid_t server_start(const char *program, const char *dir, const char *model, int port, int context, const char *log, char err[ERR_MAX]);
bool server_alive(pid_t pid);                  /* reaps it once it has ended */
void server_stop(pid_t pid);                   /* only for a pid from server_start */
char *server_log_tail(const char *log, int lines); /* the last ones; caller frees */
#endif
