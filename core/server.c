#include "server.h"
#include "http.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static bool collect(void *ctx, int status, const char *data, size_t n) {
    buf *b = ctx;
    if (status == 200 && b->len < 1 << 20) buf_add(b, data, n);
    return true;
}
bool server_probe(int port, model_info *m) {
    char err[ERR_MAX];
    buf b = {0};
    *m = (model_info){0};
    if (http_request(port, "GET", "/v1/models", NULL, 3000, NULL, collect, &b, err) == 200) {
        json *j = json_parse(buf_str(&b));
        const json *d = json_first(json_get(j, "data"));
        m->online = d != NULL;
        const char *name = json_str(json_get(d, "name"));
        snprintf(m->name, sizeof m->name, "%s", name ? name : "");
        m->context = (int)json_num(json_get(d, "context_length"), 0);
        for (const json *i = json_first(json_get(json_get(d, "architecture"), "input_modalities")); i; i = i->next)
            if (json_str(i) && !strcmp(i->str, "image")) m->vision = true;
        for (const json *i = json_first(json_get(d, "supported_parameters")); i; i = i->next)
            if (json_str(i) && !strcmp(i->str, "inject")) m->inject = true;
        json_free(j);
    }
    buf_free(&b);
    return m->online;
}
bool server_dir_valid(const char *dir) {
    char p[PATH_MAX];
    if (snprintf(p, sizeof p, "%s/ds4-server", dir) < (int)sizeof p && !access(p, X_OK)) return true;
    return snprintf(p, sizeof p, "%s/ds4_server.c", dir) < (int)sizeof p && !access(p, R_OK);
}
/* These files hold a part of a model, or something that goes with one. */
static bool whole_model(const char *path, const char *name) {
    size_t n = strlen(name);
    char magic[4] = "";
    if (n < 6 || strcmp(name + n - 5, ".gguf") || strstr(name, "DSpark-support") || strstr(name, "Vision-Encoder") || strstr(name, "mmproj")
        || (n > 12 && !strcmp(name + n - 12, "-Vision.gguf"))) return false;
    const char *of = strstr(name, "-of-");
    if (of && of - name >= 5 && strspn(of - 5, "0123456789") == 5 && strspn(of + 4, "0123456789") == 5) return false;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
    if (fd < 0) return false;
    bool ok = read(fd, magic, 4) == 4 && !memcmp(magic, "GGUF", 4);
    close(fd);
    return ok;
}
static int by_name(const void *a, const void *b) { return strcasecmp(((const model_file *)a)->name, ((const model_file *)b)->name); }
int server_models(const char *dir, model_file *out, int max) {
    char p[PATH_MAX], real[PATH_MAX], linked[PATH_MAX] = "";
    int n = 0;
    if (snprintf(p, sizeof p, "%s/ds4flash.gguf", dir) >= (int)sizeof p || !realpath(p, linked)) linked[0] = 0;
    for (int k = 0; k < 2; k++) {
        if (snprintf(p, sizeof p, "%s%s", dir, k ? "" : "/gguf") >= (int)sizeof p) continue;
        DIR *d = opendir(p);
        for (struct dirent *e; d && n < max && (e = readdir(d));) {
            struct stat st;
            const char *base;
            bool seen = false;
            if (snprintf(p, sizeof p, "%s%s/%s", dir, k ? "" : "/gguf", e->d_name) >= (int)sizeof p || !realpath(p, real)) continue;
            base = strrchr(real, '/') + 1;
            for (int i = 0; i < n; i++) if (!strcmp(out[i].path, real)) seen = true; /* a link to it */
            if (seen || strlen(real) >= sizeof out->path || stat(real, &st) || !S_ISREG(st.st_mode) || !whole_model(real, base)) continue;
            model_file *m = &out[n++];
            *m = (model_file){.size = (double)st.st_size, .linked = !strcmp(real, linked)};
            snprintf(m->path, sizeof m->path, "%s", real);
            snprintf(m->name, sizeof m->name, "%.*s", (int)strlen(base) - 5, base);
        }
        if (d) closedir(d);
    }
    qsort(out, (size_t)n, sizeof *out, by_name);
    return n;
}
extern char **environ;
pid_t server_start(const char *program, const char *dir, const char *model, int port, int context, const char *log, char err[ERR_MAX]) {
    char ports[16], ctx[16];
    snprintf(ports, sizeof ports, "%d", port);
    snprintf(ctx, sizeof ctx, "%d", context);
    char *argv[] = {"./ds4-server", "--ssd-streaming", "--ctx", ctx, "--port", ports, model ? "-m" : NULL, (char *)model, NULL};
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    pid_t pid = 0;
    posix_spawn_file_actions_init(&fa);
    posix_spawnattr_init(&at);
    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    posix_spawn_file_actions_addopen(&fa, 1, log, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    posix_spawn_file_actions_adddup2(&fa, 1, 2);
    posix_spawn_file_actions_addchdir_np(&fa, dir);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_CLOEXEC_DEFAULT);
    int e = posix_spawn(&pid, program ? program : "./ds4-server", &fa, &at, argv, environ);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    if (e) { snprintf(err, ERR_MAX, "ds4-server not started: %s", strerror(e)); return 0; }
    return pid;
}
bool server_alive(pid_t pid) { return pid > 0 && waitpid(pid, NULL, WNOHANG) == 0; }
void server_stop(pid_t pid) {
    if (!server_alive(pid)) return;
    kill(pid, SIGTERM);
    for (int i = 0; i < 50; i++) { if (!server_alive(pid)) return; usleep(100000); }
    kill(pid, SIGKILL);
    waitpid(pid, NULL, 0);
}
char *server_log_tail(const char *log, int lines) {
    char tail[4096];
    ssize_t n = 0;
    int fd = open(log, O_RDONLY | O_CLOEXEC);
    if (fd >= 0) {
        off_t size = lseek(fd, 0, SEEK_END), from = size > (off_t)sizeof tail ? size - (off_t)sizeof tail : 0;
        n = pread(fd, tail, sizeof tail, from);
        close(fd);
    }
    while (n > 0 && tail[n - 1] == '\n') n--;
    ssize_t s = n;
    while (s > 0 && (tail[s - 1] != '\n' || --lines > 0)) s--;
    return n > 0 ? utf8_clean(tail + s, (size_t)(n - s)) : xstrdup("");
}
