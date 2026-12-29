#include "blender.h"
#include "mcp.h"
#include "tools.h"
#include "blender.inc"                         /* blender_py, made from blender.py */
#include <arpa/inet.h>
#include <fcntl.h>
#include <glob.h>
#include <limits.h>
#include <pthread.h>
#include <removefile.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define RESULT_MAX (200u << 20)
#define START_MS 60000
#define TIMEOUT_MS 170000                      /* the MCP server gives up at 180 seconds */

const char *const model_file_ext[FILE_KINDS] = {"stl", "blend", "glb", "obj", "mtl"};

static const char blender_jail[] =
    "(version 1)(allow default)(deny network*)"
    "(allow network-bind network-inbound (local ip (param \"PLACE\")))"
    "(deny appleevent-send)(deny lsopen)(deny process-fork)"
    "(deny process-exec*)(allow process-exec* (literal (param \"BLENDER\")))"
    "(deny file-read-data (subpath (param \"HOME\")))"
    "(allow file-read-data (subpath (param \"ROOT\")) (subpath (param \"APP\")) (literal (param \"ADDON\")))"
    "(deny file-write*)(allow file-write* (subpath (param \"OUT\")) (literal \"/dev/null\"))";
static const char server_jail[] =
    "(version 1)(allow default)(deny network*)(allow network-outbound (remote ip (param \"PLACE\")))(deny appleevent-send)(deny lsopen)";

static struct {
    pthread_mutex_t lock;
    pid_t pid;                                 /* Blender; 0 when closed */
    mcp *server;
    char *root, out[PATH_MAX];
} live = {.lock = PTHREAD_MUTEX_INITIALIZER};

typedef struct { char blender[PATH_MAX], addon[PATH_MAX], uvx[PATH_MAX]; } places;

static bool find(places *p, char *err) {
    const char *home = getenv("HOME"), *env = getenv("BLENDER");
    char s[PATH_MAX];
    snprintf(s, sizeof s, "%s/Applications/Blender.app/Contents/MacOS/Blender", home ? home : "");
    const char *apps[] = {env ? env : "", "/Applications/Blender.app/Contents/MacOS/Blender", s};
    bool found = false;
    for (size_t i = 0; i < 3 && !found; i++) found = *apps[i] && !access(apps[i], X_OK) && realpath(apps[i], p->blender);
    if (!found) { snprintf(err, ERR_MAX, "3D Modeling needs Blender: install it in Applications."); return false; }
    snprintf(s, sizeof s, "%s/Library/Application Support/Blender/*/scripts/addons/blender_mcp_addon.py", home ? home : "");
    glob_t g = {0};
    found = !glob(s, 0, NULL, &g) && realpath(g.gl_pathv[g.gl_pathc - 1], p->addon);
    globfree(&g);
    const char *path = tool_path();
    *p->uvx = 0;
    while (*path && !*p->uvx) {
        size_t n = strcspn(path, ":");
        snprintf(p->uvx, sizeof p->uvx, "%.*s/uvx", (int)n, path);
        if (access(p->uvx, X_OK)) *p->uvx = 0;
        path += n + (path[n] == ':');
    }
    if (found && *p->uvx) return true;
    snprintf(err, ERR_MAX, "The Blender harness needs its MCP server: install uv, then run \"uvx mcp-for-blender install-addon\" in a terminal.");
    return false;
}
bool blender_ready(char err[ERR_MAX]) { places p; return find(&p, err); }

static bool slurp(const char *name, buf *out) {
    char p[PATH_MAX + 32];
    struct stat st;
    snprintf(p, sizeof p, "%s/%s", live.out, name);
    int fd = open(p, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    bool ok = fd >= 0 && !fstat(fd, &st) && S_ISREG(st.st_mode) && st.st_size <= RESULT_MAX;
    char data[65536];
    ssize_t n = 0;
    while (ok && (n = read(fd, data, sizeof data)) > 0) buf_add(out, data, (size_t)n);
    if (fd >= 0) close(fd);
    return ok && !n && out->len;
}
static void forget(const char *name) {
    char p[PATH_MAX + 32];
    snprintf(p, sizeof p, "%s/%s", live.out, name);
    unlink(p);
}
static void shut(void) {
    mcp_close(live.server);
    live.server = NULL;
    if (live.pid) tool_kill(live.pid);
    live.pid = 0;
    if (*live.out) removefile(live.out, NULL, REMOVEFILE_RECURSIVE);
    *live.out = 0;
    free(live.root);
    live.root = NULL;
}
static bool running(void) {
    if (live.pid && waitpid(live.pid, NULL, WNOHANG) == live.pid) live.pid = 0; /* the user closed it */
    return live.pid != 0;
}
static int free_port(void) {
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    socklen_t n = sizeof a;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    bool ok = fd >= 0 && !bind(fd, (struct sockaddr *)&a, n) && !getsockname(fd, (struct sockaddr *)&a, &n);
    if (fd >= 0) close(fd);
    return ok ? ntohs(a.sin_port) : 0;
}

/* Leaves Blender and its server running for this project, or err set. */
static bool begin(const char *root, atomic_bool *stop, char *err) {
    if (running() && live.server && !strcmp(live.root, root)) return true;
    shut();
    places p;
    if (!find(&p, err)) return false;
    const char *tmp = getenv("TMPDIR"), *home = getenv("HOME"), *user = getenv("USER");
    char made[PATH_MAX], runner[PATH_MAX + 32], log[PATH_MAX + 32], ready[PATH_MAX + 32], app[PATH_MAX], real_home[PATH_MAX], port[16];
    snprintf(made, sizeof made, "%s/ds4-gui.XXXXXX", tmp && *tmp ? tmp : "/tmp");
    if (!mkdtemp(made) || !realpath(made, live.out)) { *live.out = 0; snprintf(err, ERR_MAX, "cannot make a temporary folder"); return false; }
    live.root = xstrdup(root);
    snprintf(runner, sizeof runner, "%s/start.py", live.out);
    snprintf(log, sizeof log, "%s/log.txt", live.out);
    snprintf(ready, sizeof ready, "%s/ready", live.out);
    snprintf(port, sizeof port, "%d", free_port());
    FILE *f = fopen(runner, "w");
    bool ok = f && fwrite(blender_py, 1, blender_py_len, f) == blender_py_len;
    if (f && fclose(f)) ok = false;
    snprintf(app, sizeof app, "%s", p.blender);
    char *inside = strstr(app, "/Contents/MacOS/");
    if (inside) *inside = 0;
    if (!home || !realpath(home, real_home)) snprintf(real_home, sizeof real_home, "/Users");

    enum { BLENDER, HOME, ROOT, APP, ADDON, OUT, PLACE, TMP, RES, PORT, PATH, USER_, VARS };
    buf v[VARS] = {0};
    buf_printf(&v[BLENDER], "BLENDER=%s", p.blender); buf_printf(&v[HOME], "HOME=%s", real_home); buf_printf(&v[ROOT], "ROOT=%s", root);
    buf_printf(&v[APP], "APP=%s", app); buf_printf(&v[ADDON], "ADDON=%s", p.addon); buf_printf(&v[OUT], "OUT=%s", live.out);
    buf_printf(&v[PLACE], "PLACE=localhost:%s", port); buf_printf(&v[TMP], "TMPDIR=%s", live.out);
    buf_printf(&v[RES], "BLENDER_USER_RESOURCES=%s/user", live.out); buf_printf(&v[PORT], "BLENDER_PORT=%s", port);
    buf_printf(&v[PATH], "PATH=%s", tool_path()); buf_printf(&v[USER_], "USER=%s", user ? user : "");
    bool hidden = getenv("DS4_BLENDER_HIDDEN") != NULL; /* tests */
    char *blender[] = {"/usr/bin/sandbox-exec", "-D", v[BLENDER].p, "-D", v[HOME].p, "-D", v[ROOT].p, "-D", v[APP].p, "-D", v[ADDON].p, "-D", v[OUT].p,
                       "-D", v[PLACE].p, "-p", (char *)blender_jail, p.blender, hidden ? "--background" : "--no-window-focus", "--factory-startup",
                       "--python-exit-code", "1", "--python", runner, "--", p.addon, port, live.out, NULL};
    char *blender_env[] = {v[HOME].p, v[TMP].p, v[RES].p, v[USER_].p, "PATH=/usr/bin:/bin", "LANG=en_US.UTF-8", NULL};
    char *server[] = {"/usr/bin/sandbox-exec", "-D", v[PLACE].p, "-p", (char *)server_jail, p.uvx, "--offline", "mcp-for-blender", NULL};
    char *server_env[] = {v[HOME].p, v[TMP].p, v[PATH].p, v[USER_].p, v[PORT].p, "BLENDER_HOST=127.0.0.1", "DISABLE_TELEMETRY=1", "LANG=en_US.UTF-8", NULL};
    if (!ok) snprintf(err, ERR_MAX, "cannot write to the temporary folder");
    else ok = (live.pid = tool_spawn(live.out, blender, blender_env, -1, -1, log, err)) != 0;
    long long deadline = now_ms() + START_MS;
    while (ok && access(ready, F_OK)) {
        if (!running()) { snprintf(err, ERR_MAX, "Blender quit while starting"); ok = false; }
        else if (stop && atomic_load(stop)) { snprintf(err, ERR_MAX, "stopped by the user"); ok = false; }
        else if (now_ms() > deadline) { snprintf(err, ERR_MAX, "Blender did not start in time"); ok = false; }
        else usleep(50000);
    }
    char why[ERR_MAX] = "";
    if (ok && !(live.server = mcp_open(live.out, server, server_env, log, START_MS, stop, why))) {
        snprintf(err, ERR_MAX, "The Blender MCP server did not start (%.200s). Running \"uvx mcp-for-blender\" once in a terminal downloads it.", why);
        ok = false;
    }
    for (size_t i = 0; i < VARS; i++) buf_free(&v[i]);
    if (!ok) shut();
    return ok;
}

/* The lock is held. After a failure to answer nothing is known about the
 * scene, or a script may be running forever: start again next time. */
static bool send_code(const char *code, atomic_bool *stop, buf *said, char *err) {
    buf args = {0};
    buf_puts(&args, "{\"code\":");
    buf_json(&args, code);
    buf_puts(&args, "}");
    bool ok = mcp_call(live.server, "execute_blender_code", args.p, TIMEOUT_MS, stop, said, NULL, err);
    buf_free(&args);
    if (!ok && !said->len) {
        if (!running()) snprintf(err, ERR_MAX, "Blender was closed: the next call opens it again");
        shut();
    }
    return ok;
}
bool blender_code(const char *root, const char *code, atomic_bool *stop, buf *report) {
    char err[ERR_MAX] = "";
    pthread_mutex_lock(&live.lock);
    bool ok = begin(root, stop, err) && send_code(code, stop, report, err);
    pthread_mutex_unlock(&live.lock);
    if (!report->len) buf_puts(report, *err ? err : "(no output)");
    static const char done[] = "Code executed successfully: ";
    if (ok && strncmp(report->p, done, sizeof done - 1)) ok = false; /* it reports errors as plain text */
    return ok;
}
bool blender_run(const char *root, const char *script, const char *view, unsigned files, atomic_bool *stop, buf *report, buf *result) {
    char err[ERR_MAX] = "";
    char name[FILE_KINDS][32];
    int count = view ? 1 : FILE_KINDS;
    for (int i = 0; i < count; i++) snprintf(name[i], sizeof name[i], "%s%s", view ? "view.png" : "model.", view ? "" : model_file_ext[i]);
    buf code = {0}, said = {0}, text = {0};
    buf_puts(&code, "ds4_run(");
    buf_json(&code, script);
    buf_puts(&code, ", ");
    buf_json(&code, view ? view : "");
    buf_puts(&code, ", \"");
    for (int i = 0, n = 0; i < FILE_MTL; i++) if (files >> i & 1) buf_printf(&code, "%s%s", n++ ? "," : "", model_file_ext[i]);
    buf_puts(&code, "\")");
    pthread_mutex_lock(&live.lock);
    bool ok = begin(root, stop, err);
    if (ok) {
        forget("report.txt");
        for (int i = 0; i < count; i++) forget(name[i]);
        ok = send_code(code.p, stop, &said, err);
        if (ok && slurp("report.txt", &text)) {
            buf_puts(report, text.p + 1);
            ok = *text.p == '1';
            bool got = ok;
            for (int i = 0; i < count && got; i++)
                if (view || files >> i & 1) got = slurp(name[i], &result[i]);
                else if (i == FILE_MTL && files >> FILE_OBJ & 1) slurp(name[i], &result[i]); /* none without materials */
            if (ok && !got) { buf_puts(report, "\nBlender left no result."); ok = false; }
        } else {
            ok = false;
            buf_puts(report, *err ? err : said.len ? said.p : "Blender gave no answer.");
        }
    } else buf_puts(report, err);
    pthread_mutex_unlock(&live.lock);
    buf_free(&code);
    buf_free(&said);
    buf_free(&text);
    return ok;
}
void blender_close(void) {
    pthread_mutex_lock(&live.lock);
    shut();
    pthread_mutex_unlock(&live.lock);
}
