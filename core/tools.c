#include "tools.h"
#include "blender.h"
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
#include <sys/xattr.h>
#include <time.h>
#include <unistd.h>

#define OUTPUT_MAX 12000                       /* tool output shares a small context */
#define READ_MAX (5 * 1024 * 1024)

#define FN(name, desc, props, req) "{\"type\":\"function\",\"function\":{\"name\":\"" name "\",\"description\":\"" desc \
    "\",\"parameters\":{\"type\":\"object\",\"properties\":{" props "},\"required\":[" req "]}}}"
#define S(n) "\"" n "\":{\"type\":\"string\"}"
#define I(n) "\"" n "\":{\"type\":\"integer\"}"
#define COMMON_TOOLS \
    FN("ask", "Ask the user one question with 2 to 8 short options to choose from. The user can also write another answer, so do not add an option for that. multiple: more than one option can be chosen.", \
       S("question") ",\"options\":{\"type\":\"array\",\"items\":{\"type\":\"string\"}},\"multiple\":{\"type\":\"boolean\"}", "\"question\",\"options\"") "," \
    FN("list", "List one directory.", S("path"), "\"path\"") "," \
    FN("read", "Read a text file. Long files are cut: use start_line to continue.", S("path") "," I("start_line") "," I("max_lines"), "\"path\"") "," \
    FN("write", "Create or overwrite a text file.", S("path") "," S("content"), "\"path\",\"content\"") "," \
    FN("edit", "Replace one exact, unique text match in a file.", S("path") "," S("old") "," S("new"), "\"path\",\"old\",\"new\"") ","

static const struct { const char *name, *goal, *tools; } modes[] = {
    [MODE_CODE] = {"Code",
    "You are a coding agent working in %s. Use the tools to inspect and change the project; prefer edit for small changes. "
    "Paths are relative to the project. Be concise.",
    "[" COMMON_TOOLS
    FN("bash", "Run a shell command in the project directory. Default timeout 120 seconds. Background processes end with the command.", S("command") "," I("timeout_sec"), "\"command\"")
    "]"},
    [MODE_3D] = {"3D Modeling",
    "You are a 3D modeling agent working in %s. Your goal is a finished 3D model that matches the request. "
    "A model is a Python script for Blender, saved in the project. 1 unit is 1 mm, Z is up, the print bed is z=0. Paths are relative to the project.\n\n"
    "How to work:\n"
    "1. You must know what the model is for. If the user has not said it, start with ask, multiple true, in the user's language, with these options: "
    "3D printing (.stl); editing it in Blender (.blend); web, games or rendering, with colors (.glb); other 3D programs (.obj). The answer gives the formats for model:\n"
    "- stl: one closed solid, so join the parts. Walls at least 1.2 mm. The file has no colors.\n"
    "- blend, glb, obj without stl: leave the parts as separate objects, each with a clear name (o.name = \"left ear\") and its color. Surfaces may be open. For glb stay under 100000 triangles.\n"
    "- stl with others: color each part, then join them. The colors stay on the joined parts.\n"
    "2. write the script, with the sizes as named variables at the top. If the user gives no size, choose a sensible one and say so.\n"
    "3. model builds it, measures it and saves the files next to the script. Fix what it reports.\n"
    "4. look shows it to you. Compare the picture with the request: every part present, right place, right proportions, right colors, attached.\n"
    "If there is a reference picture, pass it to look and find the view with the same angle. List the differences in outline, proportions and parts, fix the biggest first.\n"
    "5. Correct with edit and repeat 3 and 4. Finish only when the measures and the picture are right. Then give the size and the files in two lines.\n"
    "Before writing, think how the object is used: what goes in it or rests on it needs room (a phone in its case is 80 x 165 x 12 mm), moving parts and lids 0.3 mm of play. Check that room in the picture.\n"
    "Parts to be joined must overlap by at least 0.5 mm; cutters must stick out of the surface they open.\n\n"
    "These functions are ready in every script, no import needed. Prefer them to bpy. Angles are in degrees. at is the center of the base, for sphere and torus the center:\n"
    "box(x, y, z, at=(0,0,0)); cylinder(r, h, at, r2=None, sides=96), r2 is the top radius, sides=6 makes a hexagon; sphere(r, at); torus(r, thickness, at) lies flat; "
    "extrude(points, h, at) raises a 2D outline [(x,y), ...]; rotate(extrude(side, w), x=90) stands it up: y becomes the height, w goes from 0 to -Y. Best for stands, brackets, hooks\n"
    "lathe(points, at) turns a closed outline [(r,z), ...] around Z: vases, cups, knobs; tube(points, d) is a round bar of diameter d through 3D points, smooth=False for sharp bends: handles, hooks\n"
    "cut(a, b, ...), join(a, b, ...), common(a, b, ...) change a, use up the others and return a\n"
    "round_edges(o, r), best before cutting holes; color(o, \"#F7D02C\") paints the whole object, so color parts before join or cut, which keep the color of each; move(o, x=0, y=0, z=0); rotate(o, x=0, y=0, z=0) turns around the origin, so rotate first and move after; copy(o)\n"
    "All return the object. bpy, bmesh, math, Vector and Matrix are there too.\n\n"
    "Example, a box with a screw hole:\n"
    "W, D, H, WALL = 60, 40, 25, 2\n"
    "body = round_edges(box(W, D, H), 3)\n"
    "body = cut(body, box(W - 2*WALL, D - 2*WALL, H, at=(0, 0, WALL)))\n"
    "body = cut(body, cylinder(2, 10, at=(0, 0, -1)))\n"
    "A handle on a cup of radius 40, joined before the cup is hollowed:\n"
    "cup = join(cup, tube([(38,0,70), (62,0,66), (62,0,30), (38,0,24)], 9))\n\n"
    "Be concise.",
    "[" COMMON_TOOLS
    FN("model", "Build the model of a script, measure it and save the files next to the script. formats: one or more of stl, blend, glb, obj, separated by commas.", S("path") "," S("formats"), "\"path\",\"formats\"") ","
    FN("look", "Build the model of a script and see a picture of it. view: all (four views, the default), corner, front, back, left, right, top, bottom. A single view is larger. "
       "view can also be the camera angle, turn,up in degrees: 0,0 is the front, 30,20 from its right and above. "
       "reference puts a picture next to it to compare: attached for the last one from the user, or an image file of the project.",
       S("path") "," S("view") "," S("reference"), "\"path\"") ","
    FN("blender", "Run Python in the Blender window the user is watching, to inspect or try something. Print what you need. The next model or look rebuilds the scene from the script, so changes to keep go in the script.", S("code"), "\"code\"")
    "]"},
};
const char *mode_name(agent_mode m) { return modes[m].name; }
const char *mode_goal(agent_mode m) { return modes[m].goal; }
const char *mode_tools(agent_mode m) { return modes[m].tools; }

bool tool_exists(agent_mode m, const char *name) {
    buf b = {0};
    buf_printf(&b, "\"function\":{\"name\":\"%s\",", name);
    bool found = strstr(modes[m].tools, b.p) != NULL;
    buf_free(&b);
    return found;
}
bool tool_needs_approval(const char *name) { return strcmp(name, "list") && strcmp(name, "read") && strcmp(name, "look") && strcmp(name, "blender") && strcmp(name, "ask"); }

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
static char *run_program(const char *root, char *const argv[], int timeout, atomic_bool *stop, bool *ok) {
    size_t n = 0;
    while (environ[n]) n++;
    char **env = xcalloc(n + 2, sizeof *env);
    buf path = {0}, out = {0}, res = {0};
    buf_printf(&path, "PATH=%s", tool_path());
    size_t k = 0;
    for (size_t i = 0; i < n; i++) if (strncmp(environ[i], "PATH=", 5)) env[k++] = environ[i];
    env[k] = path.p;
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
    free(env);
    buf_free(&path);
    buf_free(&out);
    return buf_take(&res);
}

/* model writes the .stl next to the script; look only makes a picture. */
/* What model saved is marked with its size and time. If they no longer match,
 * someone else wrote the file, and building again must not lose their work. */
#define MARK "ds4-gui.saved"
static void mark_of(const struct stat *st, char out[64]) {
    snprintf(out, 64, "%lld %lld.%09ld", (long long)st->st_size, (long long)st->st_mtimespec.tv_sec, st->st_mtimespec.tv_nsec);
}
static void mark(const char *file) {
    struct stat st;
    char m[64];
    if (stat(file, &st)) return;
    mark_of(&st, m);
    setxattr(file, MARK, m, strlen(m), 0, XATTR_NOFOLLOW);
}
static bool ours(const char *file) {
    struct stat st;
    char m[64], was[64] = "";
    if (stat(file, &st)) return errno == ENOENT;
    mark_of(&st, m);
    ssize_t n = getxattr(file, MARK, was, sizeof was - 1, 0, XATTR_NOFOLLOW);
    return n > 0 && !strcmp(was, m);
}
static bool parse_formats(const json *f, unsigned *files) {
    const char *s = json_str(f);
    *files = 0;
    if (!s) {                                  /* some models send a list */
        const json *one = json_first(f);
        for (; one; one = one->next) { unsigned bit; if (!json_str(one) || !parse_formats(one, &bit)) return false; *files |= bit; }
        return *files != 0;
    }
    while (*(s += strspn(s, " ,."))) {
        size_t n = strcspn(s, " ,"), i = 0;
        while (i < FILE_MTL && (strlen(model_file_ext[i]) != n || strncasecmp(s, model_file_ext[i], n))) i++;
        if (i == FILE_MTL) return false;
        *files |= 1u << i;
        s += n;
    }
    return *files != 0;
}

static char *run_script(const char *root, const char *path, const char *view, unsigned files, const char *reference, const attachment *given,
                        atomic_bool *stop, bool *ok, attachment *image) {
    char file[PATH_MAX], name[PATH_MAX], real[PATH_MAX], err[ERR_MAX] = "", to[FILE_KINDS][PATH_MAX];
    if (!resolve(root, path, false, file, err)) return failed(ok, err);
    size_t n = strlen(path);
    if (n < 4 || strcmp(path + n - 3, ".py")) return failed(ok, "path must be a .py script");
    if (files >> FILE_OBJ & 1) files |= 1u << FILE_MTL;
    for (int i = 0; i < FILE_KINDS && !view; i++) if (files >> i & 1) {
        if (snprintf(name, sizeof name, "%.*s.%s", (int)n - 3, path, model_file_ext[i]) >= (int)sizeof name) return failed(ok, "path too long");
        if (!resolve(root, name, true, to[i], err)) return failed(ok, err);
        if (i != FILE_STL && !ours(to[i])) {
            snprintf(err, sizeof err, "%.300s was made or changed by the user, so it is not replaced. Save the script under another name and build that one.", name);
            return failed(ok, err);
        }
    }
    files &= ~(1u << FILE_MTL);
    attachment ref = {0}, mine = {0};
    if (reference && !strcmp(reference, "attached")) {
        if (!given) return failed(ok, "the user attached no picture");
    } else if (reference) {
        if (!resolve(root, reference, false, real, err)) return failed(ok, err);
        if (!attach_load(real, NULL, 0, true, &ref, err) || ref.kind != ATTACH_IMAGE) { attach_free(&ref); return failed(ok, *err ? err : "reference must be a picture"); }
        given = &ref;
    }
    buf report = {0}, results[FILE_KINDS] = {0}, b = {0}, saved = {0};
    buf result = {0};
    *ok = blender_run(root, file, view, files, stop, &report, view ? &result : results);
    if (*ok && view && reference) {
        *ok = attach_load("view.png", result.p, result.len, true, &mine, err) && attach_beside(given, &mine, image);
        attach_free(&mine);
        if (*ok) buf_puts(&b, "Left: the reference. Right: your model.\n");
    } else if (*ok && view) *ok = attach_load("view.png", result.p, result.len, true, image, err);
    else for (int i = 0; i < FILE_KINDS && *ok; i++) if (results[i].len) {
        *ok = save(to[i], results[i].p, results[i].len, err);
        if (*ok) {
            mark(to[i]);
            buf_printf(&saved, "%s%.*s.%s", saved.len ? ", " : "", (int)n - 3, path, model_file_ext[i]);
        }
    }
    if (!*ok) buf_printf(&b, "error: %s%s", *err ? err : "", *err ? "\n" : "");
    char *text = clip(buf_str(&report), report.len);
    buf_puts(&b, text);
    if (saved.len) buf_printf(&b, "\nSaved %s", saved.p);
    buf_free(&saved);
    for (int i = 0; i < FILE_KINDS; i++) buf_free(&results[i]);
    free(text);
    attach_free(&ref);
    buf_free(&report);
    buf_free(&result);
    return buf_take(&b);
}

char *tool_run(agent_mode m, const char *root, const char *name, const json *a, atomic_bool *stop, bool *ok, attachment *image, const attachment *given) {
    char file[PATH_MAX], err[ERR_MAX] = "";
    const char *path = json_str(json_get(a, "path"));
    *ok = false;
    *image = (attachment){0};
    if (!tool_exists(m, name)) return failed(ok, "unknown tool");
    if (!strcmp(name, "model") || !strcmp(name, "look")) {
        const char *view = json_str(json_get(a, "view")), *reference = json_str(json_get(a, "reference"));
        bool look = !strcmp(name, "look");
        unsigned files = 0;
        if (!look && !parse_formats(json_get(a, "formats"), &files))
            return failed(ok, "formats must be one or more of stl, blend, glb, obj. If the user has not said what the model is for, use ask first");
        if (!look || (reference && !*reference)) reference = NULL;
        return run_script(root, path, !look ? NULL : view && *view ? view : reference ? "corner" : "all", files, reference, given, stop, ok, image);
    }
    if (!strcmp(name, "blender")) {
        const char *code = json_str(json_get(a, "code"));
        if (!code || !*code) return failed(ok, "code is required");
        buf said = {0};
        *ok = blender_code(root, code, stop, &said);
        char *text = clip(said.p, said.len);
        buf_free(&said);
        return text;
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
        return run_program(root, argv, arg_int(a, "timeout_sec", 120, 1, 600), stop, ok);
    }
    return failed(ok, "unknown tool");
}
