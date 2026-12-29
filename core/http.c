#include "http.h"
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>

/* Short polls keep Stop responsive without sharing the socket across threads. */
static int ready(int fd, short what, int idle_ms, atomic_bool *stop, char *err) {
    for (int waited = 0;; waited += 100) {
        if (stop && atomic_load(stop)) return HTTP_STOPPED;
        struct pollfd p = {.fd = fd, .events = what};
        int r = poll(&p, 1, 100);
        if (r > 0) return 0;
        if (r < 0 && errno != EINTR) { snprintf(err, ERR_MAX, "%s", strerror(errno)); return HTTP_ERROR; }
        if (idle_ms && waited >= idle_ms) { snprintf(err, ERR_MAX, "ds4-server does not answer"); return HTTP_ERROR; }
    }
}

int http_request(int port, const char *method, const char *path, const char *body, int idle_ms,
                 atomic_bool *stop, http_sink sink, void *ctx, char err[ERR_MAX]) {
    int result = HTTP_ERROR, status = 0, on = 1;
    buf out = {0}, head = {0};
    size_t body_len = body ? strlen(body) : 0;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) { snprintf(err, ERR_MAX, "%s", strerror(errno)); return HTTP_ERROR; }
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons((uint16_t)port), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    if (connect(fd, (struct sockaddr *)&a, sizeof a)) {
        snprintf(err, ERR_MAX, "ds4-server not reachable on port %d", port);
        goto done;
    }
    fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK);

    buf_printf(&out, "%s %s HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nContent-Type: application/json\r\n"
               "Content-Length: %zu\r\nConnection: close\r\n\r\n", method, path, port, body_len);
    buf_add(&out, body ? body : "", body_len);
    for (size_t sent = 0; sent < out.len;) {
        int r = ready(fd, POLLOUT, idle_ms, stop, err);
        if (r) { result = r; goto done; }
        ssize_t n = send(fd, out.p + sent, out.len - sent, 0);
        if (n > 0) sent += (size_t)n;
        else if (errno == EPIPE || errno == ECONNRESET) break; /* a refusal may still be readable */
        else if (errno != EAGAIN && errno != EINTR) { snprintf(err, ERR_MAX, "%s", strerror(errno)); goto done; }
    }
    for (;;) {
        char data[16384];
        int r = ready(fd, POLLIN, idle_ms, stop, err);
        if (r) { result = r; goto done; }
        ssize_t n = recv(fd, data, sizeof data, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EINTR) continue;
            snprintf(err, ERR_MAX, "connection to ds4-server lost: %s", strerror(errno));
            goto done;
        }
        if (n == 0) break;
        if (status) {
            if (sink(ctx, status, data, (size_t)n)) continue;
            result = HTTP_STOPPED;
            goto done;
        }
        buf_add(&head, data, (size_t)n);
        char *end = strstr(head.p, "\r\n\r\n");
        if (!end) {
            if (head.len > 65536) break;
            continue;
        }
        *end = 0;
        /* ds4-server ends every reply by closing the connection. */
        if (sscanf(head.p, "HTTP/1.%*d %d", &status) != 1 || strcasestr(head.p, "\r\nTransfer-Encoding:")) { status = 0; break; }
        size_t used = (size_t)(end - head.p) + 4;
        if (head.len > used && !sink(ctx, status, head.p + used, head.len - used)) { result = HTTP_STOPPED; goto done; }
    }
    if (status) result = status;
    else snprintf(err, ERR_MAX, "invalid reply from ds4-server");
done:
    close(fd);
    buf_free(&out);
    buf_free(&head);
    return result;
}
