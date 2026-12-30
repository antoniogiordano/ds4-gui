#include "chats.h"
#include "system.h"
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SUFFIX ".jsonl"

static bool parse_head(const char *line, chat_info *c) {
    json *j = json_parse(line);
    const char *folder = json_str(json_get(j, "folder")), *title = json_str(json_get(j, "title")), *h = json_str(json_get(j, "harness")), *mode = json_str(json_get(j, "mode"));
    bool ok = json_num(json_get(j, "chat"), 0) == 1 && folder && title && (h || mode);
    if (ok) {
        c->folder = xstrdup(folder);
        c->title = xstrdup(title);
        c->harness = xstrdup(h ? h : !strcmp(mode, "3D Modeling") ? "blender" : "code"); /* mode: chats from before harnesses */
    }
    json_free(j);
    return ok;
}
static void clear(chat_info *c) { free(c->file); free(c->folder); free(c->title); free(c->harness); *c = (chat_info){0}; }
void chats_free(chat_info *c, size_t n) {
    for (size_t i = 0; i < n; i++) clear(&c[i]);
    free(c);
}

static int newest(const void *x, const void *y) {
    const chat_info *a = x, *b = y;
    return a->when != b->when ? (a->when < b->when ? 1 : -1) : strcmp(b->file, a->file);
}
size_t chats_list(const char *dir, chat_info **out) {
    chat_info *c = NULL;
    size_t n = 0;
    DIR *d = opendir(dir);
    for (struct dirent *e; d && (e = readdir(d));) {
        size_t len = strlen(e->d_name);
        if (*e->d_name == '.' || len <= sizeof SUFFIX - 1 || strcmp(e->d_name + len - (sizeof SUFFIX - 1), SUFFIX)) continue;
        char path[PATH_MAX];
        if (snprintf(path, sizeof path, "%s/%s", dir, e->d_name) >= (int)sizeof path) continue;
        FILE *f = fopen(path, "r");
        char *line = NULL;
        size_t cap = 0;
        struct stat st;
        chat_info one = {0};
        if (f && !fstat(fileno(f), &st) && S_ISREG(st.st_mode) && getline(&line, &cap, f) > 0 && parse_head(line, &one)) {
            one.file = xstrdup(path);
            one.when = (double)st.st_mtim.tv_sec + (double)st.st_mtim.tv_nsec / 1e9;
            c = xrealloc(c, (n + 1) * sizeof *c);
            c[n++] = one;
        }
        free(line);
        if (f) fclose(f);
    }
    if (d) closedir(d);
    if (n) qsort(c, n, sizeof *c, newest);
    /* Bring each folder together, where its most recent chat is. */
    for (size_t i = 0, end; i < n; i = end) {
        end = i + 1;
        for (size_t k = end; k < n; k++) if (!strcmp(c[k].folder, c[i].folder)) {
            chat_info t = c[k];
            memmove(&c[end + 1], &c[end], (k - end) * sizeof *c);
            c[end++] = t;
        }
    }
    *out = c;
    return n;
}

static bool make_dirs(const char *dir) {
    char p[PATH_MAX];
    if (snprintf(p, sizeof p, "%s", dir) >= (int)sizeof p) return false;
    for (char *s = p + 1; *s; s++) if (*s == '/') { *s = 0; mkdir(p, 0700); *s = '/'; }
    return !mkdir(p, 0700) || errno == EEXIST;
}
int chat_create(const char *dir, const char *folder, const char *title, const char *harness, char **file, char err[ERR_MAX]) {
    char day[32], path[PATH_MAX];
    time_t now = time(NULL);
    struct tm t;
    unsigned any = 0;
    localtime_r(&now, &t);
    if (getentropy(&any, sizeof any)) any = (unsigned)getpid();
    strftime(day, sizeof day, "%Y%m%d-%H%M%S", &t);
    int n = snprintf(path, sizeof path, "%s/%s-%08x" SUFFIX, dir, day, any), fd = -1;
    if (n >= (int)sizeof path) errno = ENAMETOOLONG;
    else if (make_dirs(dir)) fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0) { snprintf(err, ERR_MAX, "%s", strerror(errno)); return -1; }
    buf b = {0};
    buf_puts(&b, "{\"chat\":1,\"folder\":");
    buf_json(&b, folder);
    buf_puts(&b, ",\"title\":");
    buf_json(&b, title);
    buf_puts(&b, ",\"harness\":");
    buf_json(&b, harness);
    buf_puts(&b, "}");
    if (!chat_write(fd, &b)) {
        snprintf(err, ERR_MAX, "%s", strerror(errno));
        close(fd);
        unlink(path);                          /* just made here */
        return -1;
    }
    *file = xstrdup(path);
    return fd;
}
bool chat_write(int fd, buf *line) {
    buf_puts(line, "\n");
    size_t at = 0;
    while (at < line->len) {
        ssize_t n = write(fd, line->p + at, line->len - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        at += (size_t)n;
    }
    bool ok = at == line->len;
    int e = errno;
    buf_free(line);
    errno = e;
    return ok;
}

static bool slurp(int fd, buf *b) {
    char part[65536];
    for (ssize_t n; (n = read(fd, part, sizeof part));) {
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) return false;
        buf_add(b, part, (size_t)n);
    }
    return true;
}
char *chat_read(const char *file, chat_info *info, char err[ERR_MAX]) {
    buf b = {0};
    int fd = open(file, O_RDONLY | O_CLOEXEC);
    bool ok = fd >= 0 && slurp(fd, &b);
    if (!ok) snprintf(err, ERR_MAX, "This chat cannot be read: %s", strerror(errno));
    if (fd >= 0) close(fd);
    *info = (chat_info){0};
    if (ok) {
        size_t n = strcspn(buf_str(&b), "\n");
        char *head = utf8_clean(buf_str(&b), n);
        if (!(ok = parse_head(head, info))) snprintf(err, ERR_MAX, "This chat cannot be read: its file is damaged");
        free(head);
    }
    if (!ok) { buf_free(&b); return NULL; }
    info->file = xstrdup(file);
    return buf_take(&b);
}
int chat_append_to(const char *file, char err[ERR_MAX]) {
    int fd = open(file, O_RDWR | O_APPEND | O_CLOEXEC);
    off_t end = fd < 0 ? -1 : lseek(fd, 0, SEEK_END), keep = end;
    char c = 0;
    while (keep > 0 && pread(fd, &c, 1, keep - 1) == 1 && c != '\n') keep--;
    if (end < 0 || (keep < end && ftruncate(fd, keep))) {
        snprintf(err, ERR_MAX, "%s", strerror(errno));
        if (fd >= 0) close(fd);
        return -1;
    }
    return fd;
}
