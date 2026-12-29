#include "tools.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define OUTPUT_MAX 12000                       /* tool output shares a small context */
#define READ_MAX (5 * 1024 * 1024)

#define FN(name, desc, props, req) "{\"type\":\"function\",\"function\":{\"name\":\"" name "\",\"description\":\"" desc \
    "\",\"parameters\":{\"type\":\"object\",\"properties\":{" props "},\"required\":[" req "]}}}"
#define S(n) "\"" n "\":{\"type\":\"string\"}"
#define I(n) "\"" n "\":{\"type\":\"integer\"}"
static const struct { const char *name, *json; bool ask; } natives[] = {
    {"ask", FN("ask", "Ask the user one question with 2 to 8 short options to choose from. The user can also write another answer, so do not add an option for that. multiple: more than one option can be chosen.", 
       S("question") ",\"options\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}},\"multiple\":{\"type\":\"boolean\"}", "\"question\",\"options\""), false},
    {"list", FN("list", "List one directory.", S("path"), "\"path\""), false},
    {"read", FN("read", "Read a text file. Long files are cut: use start_line to continue.", S("path") "," I("start_line") "," I("max_lines"), "\"path\""), false},
    {"write", FN("write", "Create or overwrite a text file.", S("path") "," S("content"), "\"path\",\"content\""), true},
    {"edit", FN("edit", "Replace one exact, unique text match in a file.", S("path") "," S("old") "," S("new"), "\"path\",\"old\",\"new\""), true},
    {"bash", FN("bash", "Run a shell command in the project directory. Default timeout 120 seconds. Background processes end with the command.", S("command") "," I("timeout_sec"), "\"command\""), true},
};
bool tool_native(const char *name, const char **description, const char **json_text, bool *ask) {
    static const char start[] = "\"description\":\"";
    for (size_t i = 0; i < sizeof natives / sizeof *natives; i++) if (!strcmp(natives[i].name, name)) {
        *json_text = natives[i].json;
        *description = strstr(natives[i].json, start) + sizeof start - 1; /* up to the next quote: none has one inside */
        *ask = natives[i].ask;
        return true;
    }
    return false;
}
const char *tool_native_name(size_t i) { return i < sizeof natives / sizeof *natives ? natives[i].name : NULL; }

static char *failed(bool *ok, const char *why) {
    buf b = {0};
    *ok = false;
    buf_printf(&b, "error: %s", why);
    return buf_take(&b);
}

/* Keep the head and the tail, always valid UTF-8. */
static char *clip(const char *s, size_t n) {
    if (n <= OUTPUT_MAX) return utf8_clean(s, n);
    size_t half = OUTPUT_MAX / 2, from = n - half;
    while (half && ((unsigned char)s[half] & 0xc0) == 0x80) half--;
    while (from < n && ((unsigned char)s[from] & 0xc0) == 0x80) from++;
    char *a = utf8_clean(s, half), *z = utf8_clean(s + from, n - from);
    buf b = {0};
    buf_printf(&b, "%s\n[... %zu bytes cut ...]\n%s", a, from - half, z);
    free(a);
    free(z);
    return buf_take(&b);
}

/* ---- Files ---- */

static bool within(const char *root, const char *p) {
    size_t n = strlen(root);
    return !strncmp(root, p, n) && (!p[n] || p[n] == '/' || !strcmp(root, "/"));
}

/* Resolve every symlink, then require the result to be inside root. With
 * create, the missing tail is appended to its nearest existing parent. */
static bool resolve(const char *root, const char *path, bool create, char out[PATH_MAX], char err[ERR_MAX]) {
    char full[PATH_MAX], tail[PATH_MAX] = "";
    if (!path || !*path) { snprintf(err, ERR_MAX, "path is required"); return false; }
    int n = *path == '/' ? snprintf(full, sizeof full, "%s", path) : snprintf(full, sizeof full, "%s/%s", root, path);
    if (n < 0 || n >= (int)sizeof full) { snprintf(err, ERR_MAX, "path too long"); return false; }
    while (!realpath(full, out)) {
        int e = errno;
        char *slash = strrchr(full, '/'), joined[PATH_MAX];
        if (!create || e != ENOENT || !slash) { snprintf(err, ERR_MAX, "%s: %s", path, strerror(e)); return false; }
        if (!strcmp(slash, "/..") || !strcmp(slash, "/.")) { snprintf(err, ERR_MAX, "%s: %s", path, strerror(ENOENT)); return false; }
        if (snprintf(joined, sizeof joined, "%s%s", slash[1] ? slash : "", tail) >= (int)sizeof joined) { snprintf(err, ERR_MAX, "path too long"); return false; }
        strcpy(tail, joined);
        *slash = 0;
        if (!*full) strcpy(full, "/");
    }
    if (!within(root, out)) { snprintf(err, ERR_MAX, "path outside the project folder"); return false; }
    if (strlen(out) + strlen(tail) >= PATH_MAX) { snprintf(err, ERR_MAX, "path too long"); return false; }
    strcat(out, tail);
    return true;
}

static bool load(const char *file, buf *b, char err[ERR_MAX]) {
    /* The path is already resolved: a symlink here means it was swapped. */
    int fd = open(file, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW_ANY);
    struct stat st;
    bool ok = false;
    if (fd < 0 || fstat(fd, &st)) snprintf(err, ERR_MAX, "%s", strerror(errno));
    else if (!S_ISREG(st.st_mode)) snprintf(err, ERR_MAX, "not a regular file");
    else if (st.st_size > READ_MAX) snprintf(err, ERR_MAX, "file too large");
    else {
        char data[65536];
        ssize_t n;
        while ((n = read(fd, data, sizeof data)) > 0 && b->len <= READ_MAX) buf_add(b, data, (size_t)n);
        if (n < 0) snprintf(err, ERR_MAX, "%s", strerror(errno));
        else if (b->len && memchr(b->p, 0, b->len)) snprintf(err, ERR_MAX, "binary file");
        else ok = true;
    }
    if (fd >= 0) close(fd);
    return ok;
}

static bool save(const char *file, const char *s, size_t n, char err[ERR_MAX]) {
    char dir[PATH_MAX];
    snprintf(dir, sizeof dir, "%s", file);
    for (char *p = strchr(dir + 1, '/'); p; p = strchr(p + 1, '/')) {
        *p = 0;
        if (mkdir(dir, 0755) && errno != EEXIST) { snprintf(err, ERR_MAX, "%s", strerror(errno)); return false; }
        *p = '/';
    }
    int fd = open(file, O_WRONLY | O_CREAT | O_TRUNC | O_NONBLOCK | O_CLOEXEC | O_NOFOLLOW_ANY, 0644);
    if (fd < 0) { snprintf(err, ERR_MAX, "%s", strerror(errno)); return false; }
    size_t done = 0;
    while (done < n) {
        ssize_t w = write(fd, s + done, n - done);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) break;
        done += (size_t)w;
    }
    bool ok = done == n;
    if (!ok) snprintf(err, ERR_MAX, "%s", strerror(errno));
    if (close(fd) && ok) { snprintf(err, ERR_MAX, "%s", strerror(errno)); ok = false; }
    return ok;
}

static char *list_dir(const char *dir, bool *ok) {
    struct dirent **e;
    int n = scandir(dir, &e, NULL, alphasort);
    if (n < 0) return failed(ok, strerror(errno));
    buf b = {0};
    for (int i = 0; i < n; i++) {
        if (strcmp(e[i]->d_name, ".") && strcmp(e[i]->d_name, ".."))
            buf_printf(&b, "%s%s%s", b.len ? "\n" : "", e[i]->d_name, e[i]->d_type == DT_DIR ? "/" : "");
        free(e[i]);
    }
    free(e);
    char *out = b.len ? clip(b.p, b.len) : xstrdup("(empty)");
    buf_free(&b);
    return out;
}

static int arg_int(const json *a, const char *key, int def, int lo, int hi) {
    double v = json_num(json_get(a, key), def);
    return !(v >= lo) ? lo : v > hi ? hi : (int)v;
}

static char *read_lines(const buf *f, int from, int max) {
    const char *p = buf_str(f), *end = p + f->len;
    int total = 1, line = 1, last;
    for (const char *q = p; q < end; q++) total += *q == '\n';
    while (line < from && p < end) { const char *nl = memchr(p, '\n', (size_t)(end - p)); if (!nl) { p = end; break; } p = nl + 1; line++; }
    if (from > total) { buf b = {0}; buf_printf(&b, "(the file has %d lines)", total); return buf_take(&b); }
    const char *start = p;
    for (last = from - 1; p < end && last - from + 1 < max; last++) {
        const char *nl = memchr(p, '\n', (size_t)(end - p));
        const char *next = nl ? nl + 1 : end;
        if (next - start > OUTPUT_MAX && p > start) break;
        p = next;
    }
    size_t n = (size_t)(p - start);
    bool cut = n > OUTPUT_MAX;                 /* a single enormous line */
    if (cut) n = OUTPUT_MAX;
    char *text = utf8_clean(start, n);
    buf b = {0};
    buf_puts(&b, *text || f->len ? text : "(empty)");
    free(text);
    if (cut) buf_puts(&b, "\n[line cut]");
    if (p < end) buf_printf(&b, "%s[lines %d-%d of %d]", b.len && b.p[b.len - 1] == '\n' ? "" : "\n", from, last, total);
    return buf_take(&b);
}

/* ---- Processes ---- */

long long now_ms(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1000LL + t.tv_nsec / 1000000;
}

/* in -1 is /dev/null. errors: a file, or NULL for the same place as out. */
pid_t tool_spawn(const char *cwd, char *const argv[], char *const env[], int in, int out, const char *errors, char err[ERR_MAX]) {
    pid_t pid;
    posix_spawn_file_actions_t fa;
    posix_spawnattr_t at;
    sigset_t none, defaults;
    posix_spawn_file_actions_init(&fa);
    posix_spawnattr_init(&at);
    if (in < 0) posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0);
    else posix_spawn_file_actions_adddup2(&fa, in, 0);
    if (out < 0) posix_spawn_file_actions_addopen(&fa, 1, errors, O_WRONLY | O_CREAT | O_APPEND, 0600);
    else posix_spawn_file_actions_adddup2(&fa, out, 1);
    if (errors) posix_spawn_file_actions_addopen(&fa, 2, errors, O_WRONLY | O_CREAT | O_APPEND, 0600);
    else posix_spawn_file_actions_adddup2(&fa, out, 2);
    posix_spawn_file_actions_addchdir_np(&fa, cwd);
    sigemptyset(&none);
    sigfillset(&defaults);
    posix_spawnattr_setsigmask(&at, &none);
    posix_spawnattr_setsigdefault(&at, &defaults);
    posix_spawnattr_setpgroup(&at, 0);
    posix_spawnattr_setflags(&at, POSIX_SPAWN_SETPGROUP | POSIX_SPAWN_SETSIGMASK | POSIX_SPAWN_SETSIGDEF | POSIX_SPAWN_CLOEXEC_DEFAULT);
    int e = posix_spawn(&pid, argv[0], &fa, &at, argv, env);
    posix_spawn_file_actions_destroy(&fa);
    posix_spawnattr_destroy(&at);
    if (!e) return pid;
    snprintf(err, ERR_MAX, "%s: %s", argv[0], strerror(e));
    return 0;
}
void tool_kill(pid_t pid) {
    kill(-pid, SIGKILL);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
}
int tool_process(const char *cwd, char *const argv[], char *const env[], int timeout_ms, atomic_bool *stop, buf *out, const char **why) {
    int fds[2], status = 0;
    char err[ERR_MAX];
    *why = NULL;
    if (pipe(fds)) { *why = strerror(errno); return -1; }
    fcntl(fds[0], F_SETFL, O_NONBLOCK);
    pid_t pid = tool_spawn(cwd, argv, env, -1, fds[1], NULL, err);
    close(fds[1]);
    if (!pid) { close(fds[0]); *why = "cannot start it"; return -1; }

    long long deadline = now_ms() + timeout_ms;
    bool exited = false, eof = false;
    while (!exited) {
        struct pollfd p = {.fd = eof ? -1 : fds[0], .events = POLLIN};
        poll(&p, 1, 50);
        siginfo_t si = {0};
        /* Look without reaping: the pid must stay ours until the group is killed. */
        exited = !waitid(P_PID, (id_t)pid, &si, WEXITED | WNOHANG | WNOWAIT) && si.si_pid == pid;
        char data[65536];
        ssize_t n;
        while ((n = read(fds[0], data, sizeof data)) > 0) {
            buf_add(out, data, (size_t)n);
            if (out->len > 1000000) {          /* a runaway command: keep both ends */
                memmove(out->p + 100000, out->p + out->len - 100000, 100000);
                out->len = 200000;
                break;
            }
        }
        if (n == 0) eof = true;
        if (exited) break;
        if (stop && atomic_load(stop)) *why = "stopped by the user";
        else if (now_ms() > deadline) *why = "timed out";
        if (*why) break;
    }
    kill(-pid, SIGKILL);
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    close(fds[0]);
    return *why ? -1 : status;
}

extern char **environ;
static char *path_value;
static void find_path(void) {
    const char *shell = getenv("SHELL"), *mark = "__ds4_path__", *why, *cur = getenv("PATH");
    char *argv[] = {(char *)(shell && *shell == '/' ? shell : "/bin/zsh"), "-ilc", "printf '__ds4_path__%s__ds4_path__' \"$PATH\"", NULL};
    buf out = {0};
    tool_process("/", argv, environ, 5000, NULL, &out, &why);
    char *a = out.p ? strstr(out.p, mark) : NULL, *z = a ? strstr(a + strlen(mark), mark) : NULL;
    if (z && z > a + strlen(mark)) { *z = 0; path_value = xstrdup(a + strlen(mark)); }
    else path_value = xstrdup(cur ? cur : "/usr/bin:/bin:/usr/sbin:/sbin");
    buf_free(&out);
}
const char *tool_path(void) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, find_path);
    return path_value;
}

/* The output of a program, for the model. timeout is in seconds. */
char *tool_program(const char *root, char *const argv[], char *const env[], int timeout, atomic_bool *stop, bool *ok) {
    buf out = {0}, res = {0};
    *ok = false;
    const char *why;
    int status = tool_process(root, argv, env, timeout * 1000, stop, &out, &why);
    while (out.len && out.p[out.len - 1] == '\n') out.len--;
    char *text = clip(buf_str(&out), out.len);
    buf_puts(&res, text);
    if (why) buf_printf(&res, "%s[%s]", res.len ? "\n" : "", why);
    else if (WIFSIGNALED(status)) buf_printf(&res, "%s[killed by signal %d]", res.len ? "\n" : "", WTERMSIG(status));
    else if (WEXITSTATUS(status)) buf_printf(&res, "%s[exit code %d]", res.len ? "\n" : "", WEXITSTATUS(status));
    else *ok = true;
    if (!res.len) buf_puts(&res, "(no output)");
    free(text);
    buf_free(&out);
    return buf_take(&res);
}

char *tool_run(harness *h, const char *root, const char *name, const json *a, atomic_bool *stop, bool *ok, attachment *image, const attachment *given) {
    char file[PATH_MAX], err[ERR_MAX] = "";
    const char *path = json_str(json_get(a, "path"));
    *ok = false;
    *image = (attachment){0};
    const harness_tool *known = harness_find(h, name);
    if (!known) return failed(ok, "unknown tool");
    if (known->kind != TOOL_NATIVE) {
        buf said = {0}, seen = {0}, b = {0};
        *ok = harness_run(h, known, root, a, given, stop, &said, &seen, err);
        if (*err) buf_printf(&b, "error: %s%s", err, said.len ? "\n" : "");
        if (seen.len) {
            char why[ERR_MAX];
            if (!attach_load("picture.png", seen.p, seen.len, true, image, why)) *image = (attachment){0};
        }
        char *text = clip(buf_str(&said), said.len);
        buf_puts(&b, text);
        if (!b.len) buf_puts(&b, image->data ? "Done." : "(no output)");
        free(text);
        buf_free(&said);
        buf_free(&seen);
        return buf_take(&b);
    }
    if (!strcmp(name, "list")) {
        if (!resolve(root, path ? path : ".", false, file, err)) return failed(ok, err);
        *ok = true;
        return list_dir(file, ok);
    }
    if (!strcmp(name, "read")) {
        buf f = {0};
        char *out;
        if (!resolve(root, path, false, file, err) || !load(file, &f, err)) out = failed(ok, err);
        else { *ok = true; out = read_lines(&f, arg_int(a, "start_line", 1, 1, INT_MAX / 2), arg_int(a, "max_lines", 300, 1, 100000)); }
        buf_free(&f);
        return out;
    }
    if (!strcmp(name, "write")) {
        const char *content = json_str(json_get(a, "content"));
        if (!content) return failed(ok, "content is required");
        if (!resolve(root, path, true, file, err) || !save(file, content, strlen(content), err)) return failed(ok, err);
        *ok = true;
        buf b = {0};
        buf_printf(&b, "wrote %s", path);
        return buf_take(&b);
    }
    if (!strcmp(name, "edit")) {
        const char *old = json_str(json_get(a, "old")), *new = json_str(json_get(a, "new")), *at;
        buf f = {0}, b = {0};
        if (!old || !*old || !new) return failed(ok, "old and new are required");
        if (!resolve(root, path, false, file, err) || !load(file, &f, err)) {}
        else if (!(at = strstr(buf_str(&f), old))) snprintf(err, sizeof err, "old text not found");
        else if (strstr(at + 1, old)) snprintf(err, sizeof err, "old text is not unique");
        else {
            size_t head = (size_t)(at - f.p);
            buf_add(&b, f.p, head);
            buf_puts(&b, new);
            buf_puts(&b, at + strlen(old));
            *ok = save(file, b.p, b.len, err);
        }
        buf_free(&f);
        buf_free(&b);
        if (!*ok) return failed(ok, err);
        buf_printf(&b, "edited %s", path);
        return buf_take(&b);
    }
    if (!strcmp(name, "bash")) {
        const char *cmd = json_str(json_get(a, "command"));
        if (!cmd || !*cmd) return failed(ok, "command is required");
        char *argv[] = {"/bin/bash", "-c", (char *)cmd, NULL};
        size_t n = 0, k = 0;
        while (environ[n]) n++;
        char **env = xcalloc(n + 2, sizeof *env);
        buf p = {0};
        buf_printf(&p, "PATH=%s", tool_path());
        for (size_t i = 0; i < n; i++) if (strncmp(environ[i], "PATH=", 5)) env[k++] = environ[i];
        env[k] = p.p;
        char *said = tool_program(root, argv, env, arg_int(a, "timeout_sec", 120, 1, 600), stop, ok);
        free(env);
        buf_free(&p);
        return said;
    }
    return failed(ok, "unknown tool");
}
