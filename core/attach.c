#include "attach.h"
#include "system.h"
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define FILE_MAX (100u * 1024 * 1024)

static char *slurp(const char *path, size_t *len, char *why) {
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    struct stat st;
    char *p = NULL;
    size_t got = 0;
    if (fd < 0 || fstat(fd, &st)) snprintf(why, 100, "not readable");
    else if (S_ISDIR(st.st_mode)) snprintf(why, 100, "folders cannot be attached, drop the single files");
    else if (!S_ISREG(st.st_mode)) snprintf(why, 100, "not a file");
    else if (st.st_size > FILE_MAX) snprintf(why, 100, "file too large");
    else {
        size_t size = (size_t)st.st_size;
        p = xrealloc(NULL, size + 1);
        while (got < size) {
            ssize_t n = read(fd, p + got, size - got);
            if (n <= 0) break;
            got += (size_t)n;
        }
        *len = got;
    }
    if (fd >= 0) close(fd);
    return p;
}

bool attach_load(const char *path, const void *data, size_t len, bool vision, attachment *out, char err[ERR_MAX]) {
    const char *slash = strrchr(path, '/'), *base = slash ? slash + 1 : path;
    char why[100] = "", *owned = NULL;
    bool ok = false;
    *out = (attachment){0};
    if (!data) data = owned = slurp(path, &len, why);
    if (!data) goto done;

    /* PDFs may be recognised as images too, but one page as a picture would mislead. */
    if (!(len > 4 && !memcmp(data, "%PDF", 4)) && sys_is_image(data, len)) {
        if (!vision) snprintf(why, sizeof why, "the loaded model cannot see images");
        else if (!(out->data = sys_jpeg(data, len, ATTACH_IMAGE_SIDE, &out->len))) snprintf(why, sizeof why, "image not readable");
        else {
            out->kind = ATTACH_IMAGE;
            ok = true;
        }
    } else {
        size_t i = 0, seq;
        const char *s = data;
        while (i < len && s[i] && (seq = utf8_seq(s + i, len - i))) i += seq;
        if (i < len) snprintf(why, sizeof why, "only images and text files are supported");
        else if (len > ATTACH_TEXT_MAX) snprintf(why, sizeof why, "too long: copy it into the project and ask to read it");
        else {
            out->kind = ATTACH_TEXT;
            out->len = len;
            out->data = utf8_clean(s, len);
            ok = true;
        }
    }
done:
    free(owned);
    if (ok) {
        out->name = sys_composed(utf8_clean(base, strlen(base)));
        for (char *c = out->name; *c; c++) if (*c == '\n' || *c == '\r' || *c == '`') *c = ' ';
    } else snprintf(err, ERR_MAX, "%s: %s", base, why);
    return ok;
}
void attach_free(attachment *a) { free(a->name); free(a->data); *a = (attachment){0}; }
