#ifdef __linux__
/* GdkPixbuf and GLib come with GTK, but need no window. */
#include "system.h"
#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <limits.h>
#include <linux/openat2.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

double sys_time(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

/* ---- Load ---- */

/* The library of the NVIDIA driver, when there is one. */
static int (*nv_count)(unsigned *), (*nv_device)(unsigned, void **), (*nv_load)(void *, unsigned[2]);
static void find_nvidia(void) {
    void *lib = dlopen("libnvidia-ml.so.1", RTLD_LAZY | RTLD_LOCAL);
    int (*start)(void) = NULL;
    if (!lib) return;
    *(void **)&start = dlsym(lib, "nvmlInit_v2");
    if (!start || start()) return;
    *(void **)&nv_count = dlsym(lib, "nvmlDeviceGetCount_v2");
    *(void **)&nv_device = dlsym(lib, "nvmlDeviceGetHandleByIndex_v2");
    *(void **)&nv_load = dlsym(lib, "nvmlDeviceGetUtilizationRates");
}
static bool read_file(const char *path, char *out, size_t size) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    ssize_t n = fd < 0 ? -1 : read(fd, out, size - 1);
    if (fd >= 0) close(fd);
    out[n > 0 ? n : 0] = 0;
    return n > 0;
}
int sys_gpu_load(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    int load = -1;
    unsigned n = 0, now[2];                    /* the processor, the memory */
    void *device;
    pthread_once(&once, find_nvidia);
    if (nv_count && nv_device && nv_load && !nv_count(&n))
        for (unsigned i = 0; i < n; i++) if (!nv_device(i, &device) && !nv_load(device, now) && (int)now[0] > load) load = (int)now[0];
    for (int i = 0; i < 16; i++) {             /* AMD */
        char path[80], text[16];
        snprintf(path, sizeof path, "/sys/class/drm/card%d/device/gpu_busy_percent", i);
        if (read_file(path, text, sizeof text) && atoi(text) > load) load = atoi(text);
    }
    return load;
}
static double field(const char *text, const char *name) {
    const char *at = strstr(text, name);
    return at ? strtod(at + strlen(name), NULL) : 0;
}
bool sys_usage(int pid, sys_use *u) {
    char path[64], text[4096];
    unsigned long long user, kernel;
    if (pid <= 0) return false;
    snprintf(path, sizeof path, "/proc/%d/stat", pid);
    const char *end = read_file(path, text, sizeof text) ? strrchr(text, ')') : NULL; /* the name may hold anything */
    if (!end || sscanf(end + 1, " %*c %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %llu %llu", &user, &kernel) != 2) return false;
    *u = (sys_use){.cpu = (user + kernel) * (1000000000ull / (unsigned long long)sysconf(_SC_CLK_TCK))};
    snprintf(path, sizeof path, "/proc/%d/status", pid);
    if (!read_file(path, text, sizeof text)) return false;
    u->memory = (field(text, "\nRssAnon:") + field(text, "\nRssShmem:")) * 1024; /* the model file is not counted: it can be dropped */
    snprintf(path, sizeof path, "/proc/%d/io", pid);
    if (read_file(path, text, sizeof text)) u->disk = (uint64_t)field(text, "\nread_bytes:");
    return true;
}

/* ---- Files and processes ---- */

void sys_no_sigpipe(int fd) {                  /* only for the whole program here; children start with the default */
    struct sigaction was;
    (void)fd;
    if (!sigaction(SIGPIPE, NULL, &was) && was.sa_handler == SIG_DFL) signal(SIGPIPE, SIG_IGN);
}
int sys_open(const char *path, int flags, mode_t mode) {
    struct open_how how = {.flags = (unsigned)flags, .mode = flags & O_CREAT ? mode : 0, .resolve = RESOLVE_NO_SYMLINKS};
    int fd = (int)syscall(SYS_openat2, AT_FDCWD, path, &how, sizeof how);
    if (fd >= 0 || (errno != ENOSYS && errno != EPERM)) return fd;
    return open(path, flags | O_NOFOLLOW, mode); /* before Linux 5.6, or forbidden by a container */
}
int sys_spawn(pid_t *pid, const char *program, posix_spawn_file_actions_t *fa, posix_spawnattr_t *at, int flags, char *const argv[], char *const env[]) {
    posix_spawnattr_setflags(at, (short)flags);
    posix_spawn_file_actions_addclosefrom_np(fa, 3);
    return posix_spawn(pid, program, fa, at, argv, env);
}

/* ---- Images ---- */

static GdkPixbuf *decode(const void *data, size_t len) {
    GdkPixbufLoader *l = gdk_pixbuf_loader_new();
    bool ok = gdk_pixbuf_loader_write(l, data, len, NULL);
    ok = gdk_pixbuf_loader_close(l, NULL) && ok;
    GdkPixbuf *p = ok ? gdk_pixbuf_loader_get_pixbuf(l) : NULL, *turned = p ? gdk_pixbuf_apply_embedded_orientation(p) : NULL;
    g_object_unref(l);
    return turned;
}
static void on_kind(GdkPixbufLoader *l, int w, int h, gpointer known) { (void)w; (void)h; *(bool *)known = true; gdk_pixbuf_loader_set_size(l, 1, 1); }
bool sys_is_image(const void *data, size_t len) { /* one that is damaged further on still is */
    bool known = false;
    GdkPixbufLoader *l = gdk_pixbuf_loader_new();
    g_signal_connect(l, "size-prepared", G_CALLBACK(on_kind), &known);
    for (size_t at = 0, n; at < len && !known; at += n) {
        n = len - at < 65536 ? len - at : 65536;
        if (!gdk_pixbuf_loader_write(l, (const guchar *)data + at, n, NULL)) break;
    }
    gdk_pixbuf_loader_close(l, NULL);
    known = known || gdk_pixbuf_loader_get_format(l);
    g_object_unref(l);
    return known;
}
char *sys_jpeg(const void *data, size_t len, int side, size_t *size) {
    GdkPixbuf *p = decode(data, len);
    if (!p) return NULL;
    int w = gdk_pixbuf_get_width(p), h = gdk_pixbuf_get_height(p), most = w > h ? w : h;
    if (most > side) {
        w = (int)((long long)w * side / most); h = (int)((long long)h * side / most);
        if (w < 1) w = 1;
        if (h < 1) h = 1;
    }
    /* On white: transparency would turn black. */
    GdkPixbuf *plain = gdk_pixbuf_composite_color_simple(p, w, h, GDK_INTERP_BILINEAR, 255, 8, 0xffffff, 0xffffff);
    gchar *jpeg = NULL;
    gsize n = 0;
    char *out = NULL;
    if (plain && gdk_pixbuf_save_to_buffer(plain, &jpeg, &n, "jpeg", NULL, "quality", "90", NULL)) {
        out = memcpy(xrealloc(NULL, n), jpeg, n);
        *size = n;
    }
    g_free(jpeg);
    if (plain) g_object_unref(plain);
    g_object_unref(p);
    return out;
}
char *sys_composed(char *name) {
    char *n = g_utf8_normalize(name, -1, G_NORMALIZE_NFC);
    if (!n) return name;
    free(name);
    name = xstrdup(n);
    g_free(n);
    return name;
}
#endif
