/* What the model and the computer are doing right now, and how to say it. */
#ifndef LIVE_H
#define LIVE_H
#include <stdint.h>
#include "util.h"

typedef enum { LIVE_OFF, LIVE_UNKNOWN, LIVE_IDLE, LIVE_START, LIVE_IMAGE, LIVE_PREFILL, LIVE_THINK, LIVE_TOOL, LIVE_TEXT } live_phase;
typedef struct {
    live_phase phase;                          /* LIVE_UNKNOWN: a ds4-server without /v1/status */
    double seconds;                            /* in this phase */
    int cached, prompt, done, generated, context;
    double speed;                              /* tokens/s now, reading or writing */
    double prefill_tps, output_tps;            /* now, or the last measured; 0 when never */
    char model[1024];                          /* path of the loaded file, "" when unknown */
    int gpu;                                   /* % of the whole computer, -1 when unknown */
    double cpu, memory, disk;                  /* ds4-server: % of a core, bytes, bytes read/s; -1 when unknown */
    double left;                               /* seconds to the end of the prompt, 0 when unknown */
    /* previous sample, for the rates */
    int mark;                                  /* prompt tokens at the last news from the engine, */
    double mark_at;                            /* and when: it speaks once every few thousand */
    int pid;
    uint64_t cpu_time, disk_read;
    double when;
} live_info;
/* Start from a zeroed struct and pass the same one each time. */
void live_sample(live_info *l, int port);

/* What only the app knows. */
typedef struct {
    bool busy, waiting, asking, starting;      /* waiting for a permission, for an answer */
    const char *tool;                          /* the one running, or NULL */
    double seconds;                            /* since the last of these changed */
    int tokens;                                /* context used after the last reply */
} live_app;
typedef enum { TONE_OFF, TONE_IDLE, TONE_WORK, TONE_WAIT } live_tone;
#define LIVE_METRICS 6
typedef char live_metric[48];
live_tone live_state(const live_info *l, const live_app *a, char *out, size_t size);
double live_progress(const live_info *l);      /* 0..1 while reading the prompt, 0 until the engine reports; else -1 */
void live_model(const live_info *l, char *out, size_t size); /* file name without .gguf, "" when unknown */
int live_metrics(const live_info *l, const live_app *a, live_metric out[LIVE_METRICS]); /* most useful first */
char *live_details(const live_info *l, const live_app *a); /* several lines; caller frees */
#endif
