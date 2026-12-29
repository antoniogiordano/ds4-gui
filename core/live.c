#include "live.h"
#include "http.h"
#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <libproc.h>
#include <mach/mach_time.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

static double now(void) { return (double)clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1e9; }

static int gpu_load(void) {
    int load = -1;
    io_iterator_t it = 0;
    if (IOServiceGetMatchingServices(kIOMainPortDefault, IOServiceMatching("IOAccelerator"), &it)) return -1;
    for (io_object_t o; (o = IOIteratorNext(it)); IOObjectRelease(o)) {
        CFDictionaryRef d = IORegistryEntryCreateCFProperty(o, CFSTR("PerformanceStatistics"), NULL, 0);
        if (d && CFGetTypeID(d) == CFDictionaryGetTypeID()) {
            CFNumberRef n = CFDictionaryGetValue(d, CFSTR("Device Utilization %"));
            int v;
            if (n && CFGetTypeID(n) == CFNumberGetTypeID() && CFNumberGetValue(n, kCFNumberIntType, &v) && v > load) load = v;
        }
        if (d) CFRelease(d);
    }
    IOObjectRelease(it);
    return load;
}
static void process_load(live_info *l, int pid) {
    struct rusage_info_v2 r;
    double t = now();
    if (pid <= 0 || proc_pid_rusage(pid, RUSAGE_INFO_V2, (rusage_info_t *)&r)) { l->pid = 0; l->cpu = l->memory = l->disk = -1; return; }
    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    uint64_t cpu = (r.ri_user_time + r.ri_system_time) * tb.numer / tb.denom, disk = r.ri_diskio_bytesread;
    bool same = l->pid == pid && t > l->when && cpu >= l->cpu_time && disk >= l->disk_read;
    l->cpu = same ? (double)(cpu - l->cpu_time) / 1e7 / (t - l->when) : -1;
    l->disk = same ? (double)(disk - l->disk_read) / (t - l->when) : -1;
    l->memory = (double)r.ri_phys_footprint;
    l->pid = pid; l->cpu_time = cpu; l->disk_read = disk; l->when = t;
}

static bool collect(void *ctx, int status, const char *data, size_t n) {
    buf *b = ctx;
    if (status == 200 && b->len < 1 << 16) buf_add(b, data, n);
    return true;
}
void live_sample(live_info *l, int port) {
    static const char *names[] = {[LIVE_IDLE] = "idle", "start", "image", "prefill", "think", "tool", "text"};
    char err[ERR_MAX];
    buf b = {0};
    int status = http_request(port, "GET", "/v1/status", NULL, 2000, NULL, collect, &b, err), pid = 0;
    json *j = status == 200 ? json_parse(buf_str(&b)) : NULL;
    const char *phase = json_str(json_get(j, "phase"));
    l->phase = status > 0 ? LIVE_UNKNOWN : LIVE_OFF;
    l->seconds = l->speed = l->left = 0;
    l->cached = l->prompt = l->done = l->generated = 0;
    snprintf(l->model, sizeof l->model, "%s", json_str(json_get(j, "model")) ? json_str(json_get(j, "model")) : "");
    if (status < 0) l->prefill_tps = l->output_tps = 0;
    for (int i = LIVE_IDLE; phase && i <= LIVE_TEXT; i++) if (!strcmp(phase, names[i])) l->phase = (live_phase)i;
    if (l->phase >= LIVE_IDLE) {
#define NUM(key) json_num(json_get(j, key), 0)
        pid = (int)NUM("pid");
        l->context = (int)NUM("context_length");
        l->seconds = NUM("seconds");
        l->cached = (int)NUM("cached_tokens"); l->prompt = (int)NUM("prompt_tokens");
        l->done = (int)NUM("prompt_done"); l->generated = (int)NUM("completion_tokens");
        l->prefill_tps = NUM("prefill_tps"); l->output_tps = NUM("output_tps");
        if (l->phase == LIVE_PREFILL && l->done > l->cached && l->seconds > 0) {
            if (l->done != l->mark || l->seconds < l->mark_at) { l->mark = l->done; l->mark_at = l->seconds; }
            l->speed = l->prefill_tps = (l->done - l->cached) / l->mark_at;
            l->left = (l->prompt - l->done) / l->speed - (l->seconds - l->mark_at) + 1;
            if (l->left < 1) l->left = 1;
        } else l->mark = 0;
        if (l->phase >= LIVE_THINK) l->speed = l->output_tps = NUM("recent_tps");
#undef NUM
    }
    json_free(j);
    buf_free(&b);
    l->gpu = gpu_load();
    process_load(l, pid);
}

/* 12,345 and 15.8. */
static const char *count(int n, char s[16]) {
    if (n < 1000) snprintf(s, 16, "%d", n);
    else if (n < 1000000) snprintf(s, 16, "%d,%03d", n / 1000, n % 1000);
    else snprintf(s, 16, "%d,%03d,%03d", n / 1000000, n / 1000 % 1000, n % 1000);
    return s;
}
static const char *decimal(double v, char s[16]) {
    snprintf(s, 16, v < 99.95 ? "%.1f" : "%.0f", v);
    return s;
}
static const char *duration(double t, char s[16]) {
    int n = t > 0 ? (int)t : 0;
    if (n < 60) snprintf(s, 16, "%d s", n);
    else if (n < 3600) snprintf(s, 16, "%d:%02d", n / 60, n % 60);
    else snprintf(s, 16, "%d:%02d:%02d", n / 3600 % 10000, n / 60 % 60, n % 60);
    return s;
}

void live_model(const live_info *l, char *out, size_t size) {
    const char *slash = strrchr(l->model, '/'), *name = slash ? slash + 1 : l->model, *dot = strrchr(name, '.');
    snprintf(out, size, "%.*s", (int)(dot && !strcmp(dot, ".gguf") ? (size_t)(dot - name) : strlen(name)), name);
}
double live_progress(const live_info *l) {
    return l->phase == LIVE_PREFILL && l->prompt > l->cached ? (double)(l->done - l->cached) / (l->prompt - l->cached) : -1;
}
live_tone live_state(const live_info *l, const live_app *a, char *out, size_t size) {
    char x[16], y[16], t[16];
    const char *writes = l->phase == LIVE_THINK ? "Thinking" : l->phase == LIVE_TOOL ? "Preparing an action" : "Writing";
    /* Right after Stop the model still needs a moment, so wait before blaming others. */
    const char *other = !a->busy && a->seconds > 3 ? ", for another program" : "";
    live_tone tone = TONE_WORK;
    if (a->asking) { snprintf(out, size, "Waiting for your answer, %s", duration(a->seconds, t)); return TONE_WAIT; }
    if (a->waiting) { snprintf(out, size, "Waiting for your ok, %s", duration(a->seconds, t)); return TONE_WAIT; }
    switch (l->phase) {
    case LIVE_START: snprintf(out, size, "Preparing the request, %s%s", duration(l->seconds, t), other); return tone;
    case LIVE_IMAGE: snprintf(out, size, "Looking at the image, %s%s", duration(l->seconds, t), other); return tone;
    case LIVE_PREFILL: {
        int all = l->prompt - l->cached, done = l->done - l->cached;
        /* Some models read thousands of tokens at a time and say nothing until the end. */
        if (done <= 0 && all > 0) { snprintf(out, size, "Reading %s tokens, %s%s", count(all, y), duration(l->seconds, t), other); return tone; }
        size_t n = (size_t)snprintf(out, size, "Reading %s of %s tokens", count(done, x), count(all, y));
        if (l->left > 0 && all > done && n < size) n += (size_t)snprintf(out + n, size - n, ", %s left", duration(l->left, t));
        if (n < size) snprintf(out + n, size - n, "%s", other);
        return tone;
    }
    case LIVE_THINK: case LIVE_TOOL: case LIVE_TEXT:
        snprintf(out, size, "%s: %s tokens, %s%s", writes, count(l->generated, x), duration(l->seconds, t), other);
        return tone;
    default: break;
    }
    if (a->tool) snprintf(out, size, "Running %s, %s", a->tool, duration(a->seconds, t));
    else if (a->busy) snprintf(out, size, "Working, %s", duration(a->seconds, t));
    else if (l->phase == LIVE_OFF) { snprintf(out, size, a->starting ? "Starting the model" : "Model off"); return a->starting ? TONE_WORK : TONE_OFF; }
    else { snprintf(out, size, l->phase == LIVE_IDLE ? "Idle" : "Model on"); tone = TONE_IDLE; }
    return tone;
}
static int used(const live_info *l, const live_app *a) { return l->phase > LIVE_IDLE && l->done ? l->done + l->generated : a->tokens; }
int live_metrics(const live_info *l, const live_app *a, live_metric out[LIVE_METRICS]) {
    char x[16];
    int n = 0;
#define ADD(...) snprintf(out[n++], sizeof *out, __VA_ARGS__)
    ADD("output %s tok/s", l->output_tps > 0 ? decimal(l->output_tps, x) : "–");
    ADD("prefill %s tok/s", l->prefill_tps > 0 ? decimal(l->prefill_tps, x) : "–");
    if (l->gpu >= 0) ADD("GPU %d%%", l->gpu);
    if (l->context > 0) ADD("context %d%%", (int)(100.0 * used(l, a) / l->context));
    if (l->memory >= 0) ADD("RAM %s GB", decimal(l->memory / 1073741824, x));
    if (l->disk >= 0) ADD("SSD %s GB/s", decimal(l->disk / 1e9, x));
#undef ADD
    return n;
}
char *live_details(const live_info *l, const live_app *a) {
    buf b = {0};
    char x[16], y[16], z[16], name[256];
    struct stat st;
    live_model(l, name, sizeof name);
    if (*name) {
        buf_printf(&b, "Model     %s", name);
        if (!stat(l->model, &st)) buf_printf(&b, ", %s GB", decimal((double)st.st_size / 1e9, x));
        buf_puts(&b, "\n");
    }
    if (l->phase == LIVE_OFF) buf_puts(&b, "No ds4-server answers.\n");
    else if (l->phase == LIVE_UNKNOWN) buf_puts(&b, "This ds4-server does not say what it does: quit it and reopen ds4-gui, which starts its own.\n");
    else {
        if (l->phase > LIVE_START && l->prompt) {
            buf_printf(&b, "Prompt    %s tokens: %s already in memory, %s to read\n", count(l->prompt, x), count(l->cached, y), count(l->prompt - l->cached, z));
        } else buf_puts(&b, "Prompt    –\n");
        buf_printf(&b, "Context   %s of %s tokens, summarized by itself at 70%%\n", count(used(l, a), x), count(l->context, y));
    }
    if (l->memory >= 0) {
        buf_printf(&b, "Process   pid %d, RAM %s GB", l->pid, decimal(l->memory / 1073741824, x));
        if (l->cpu >= 0) buf_printf(&b, ", CPU %.0f%% of a core", l->cpu);
        if (l->disk >= 0) buf_printf(&b, ", reading %s GB/s from disk", decimal(l->disk / 1e9, x));
        buf_puts(&b, "\n");
    }
    if (l->gpu >= 0) buf_printf(&b, "GPU       %d%%, all programs together\n", l->gpu);
    if (!b.len) buf_puts(&b, "");
    return buf_take(&b);
}
