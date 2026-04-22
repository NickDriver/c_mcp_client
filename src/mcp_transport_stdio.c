/*
 * stdio transport: fork + execvp; talk newline-delimited JSON over pipes.
 *
 * Per the MCP spec, messages MUST NOT contain embedded newlines. We enforce
 * that on the write side with an assertion, and we rely on it on the read side.
 *
 * stderr is captured and surfaced to the hook callback line by line.
 */
#include "mcp_transport.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

extern char** environ;

typedef struct {
    struct mcp_transport base;

    pid_t  pid;
    int    in_fd;   /* server's stdin (we write) */
    int    out_fd;  /* server's stdout (we read) */
    int    err_fd;  /* server's stderr (we read, non-blocking) */

    /* stdout line buffer */
    char*  rbuf;
    size_t rlen;
    size_t rcap;
    bool   eof;

    /* stderr line buffer */
    char*  ebuf;
    size_t elen;
    size_t ecap;

    mcp_transport_hooks_t hooks;
} stdio_transport_t;

static mcp_status_t stdio_send   (mcp_transport_t* t, const char* b, size_t n);
static mcp_status_t stdio_recv   (mcp_transport_t* t, char** l, size_t* n);
static void         stdio_destroy(mcp_transport_t* t);

static void close_fd(int* f) {
    if (*f >= 0) { close(*f); *f = -1; }
}

/* Build env array with additions appended to the parent's environ. Returns
 * a malloc'ed NULL-terminated array of malloc'ed strings. */
static char** build_env(const char* const* extra) {
    size_t base = 0;
    while (environ && environ[base]) base++;
    size_t add = 0;
    if (extra) while (extra[add]) add++;
    char** out = (char**)calloc(base + add + 1, sizeof *out);
    assert(out);
    size_t i = 0;
    for (size_t k = 0; k < base; ++k) { out[i] = strdup(environ[k]); assert(out[i]); ++i; }
    for (size_t k = 0; k < add;  ++k) { out[i] = strdup(extra[k]);   assert(out[i]); ++i; }
    out[i] = nullptr;
    return out;
}

mcp_transport_t* mcp_transport_stdio_spawn(const char* const* argv,
                                           const char* const* env,
                                           const mcp_transport_hooks_t* hooks) {
    assert(argv && argv[0]);

    int in_pipe[2]  = { -1, -1 };
    int out_pipe[2] = { -1, -1 };
    int err_pipe[2] = { -1, -1 };

    if (pipe(in_pipe)  != 0) goto fail_spawn;
    if (pipe(out_pipe) != 0) goto fail_spawn;
    if (pipe(err_pipe) != 0) goto fail_spawn;

    pid_t pid = fork();
    if (pid < 0) goto fail_spawn;

    if (pid == 0) {
        /* Child */
        if (dup2(in_pipe[0],  STDIN_FILENO)  < 0) _exit(127);
        if (dup2(out_pipe[1], STDOUT_FILENO) < 0) _exit(127);
        if (dup2(err_pipe[1], STDERR_FILENO) < 0) _exit(127);

        close(in_pipe[0]); close(in_pipe[1]);
        close(out_pipe[0]); close(out_pipe[1]);
        close(err_pipe[0]); close(err_pipe[1]);

        /* Make sure we don't inherit SIGPIPE to default dispositions that
         * could kill us mid-write if the parent disappears. */
        signal(SIGPIPE, SIG_DFL);

        if (env && env[0]) {
            /* Replace environ wholesale with parent's + additions. In the
             * child this is safe: the child dies after exec, so no leaks
             * matter. */
            environ = build_env(env);
        }
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wcast-qual"
        /* POSIX execvp takes char *const argv[]; the cast is safe because
         * exec does not modify argv. */
        execvp(argv[0], (char* const*)argv);
#pragma GCC diagnostic pop
        /* exec failed */
        const char msg[] = "mcp: failed to exec server\n";
        ssize_t w = write(STDERR_FILENO, msg, sizeof msg - 1);
        (void)w;
        _exit(127);
    }

    /* Parent */
    close_fd(&in_pipe[0]);
    close_fd(&out_pipe[1]);
    close_fd(&err_pipe[1]);

    /* Writes shouldn't kill us via SIGPIPE; we want EPIPE. */
    signal(SIGPIPE, SIG_IGN);

    /* Non-blocking stderr so we can peek without hanging. */
    int flags = fcntl(err_pipe[0], F_GETFL, 0);
    if (flags >= 0) (void)fcntl(err_pipe[0], F_SETFL, flags | O_NONBLOCK);

    stdio_transport_t* t = (stdio_transport_t*)calloc(1, sizeof *t);
    assert(t);
    t->base.vt_send    = stdio_send;
    t->base.vt_recv    = stdio_recv;
    t->base.vt_destroy = stdio_destroy;
    t->pid    = pid;
    t->in_fd  = in_pipe[1];
    t->out_fd = out_pipe[0];
    t->err_fd = err_pipe[0];
    t->rcap   = 4096;
    t->rbuf   = (char*)malloc(t->rcap);
    assert(t->rbuf);
    t->ecap   = 1024;
    t->ebuf   = (char*)malloc(t->ecap);
    assert(t->ebuf);
    if (hooks) t->hooks = *hooks;
    return (mcp_transport_t*)t;

fail_spawn:
    for (int i = 0; i < 2; ++i) {
        if (in_pipe[i]  >= 0) close(in_pipe[i]);
        if (out_pipe[i] >= 0) close(out_pipe[i]);
        if (err_pipe[i] >= 0) close(err_pipe[i]);
    }
    return nullptr;
}

static void stdio_destroy(mcp_transport_t* base) {
    if (!base) return;
    stdio_transport_t* t = (stdio_transport_t*)base;
    close_fd(&t->in_fd);  /* closing stdin tells server to exit */
    /* Give the child a moment to exit cleanly; then force. */
    if (t->pid > 0) {
        for (int i = 0; i < 50; ++i) {
            int status = 0;
            pid_t r = waitpid(t->pid, &status, WNOHANG);
            if (r == t->pid) { t->pid = -1; break; }
            if (r < 0) break;
            const struct timespec ts = { .tv_sec = 0, .tv_nsec = 10 * 1000 * 1000 };
            nanosleep(&ts, nullptr);
        }
        if (t->pid > 0) {
            kill(t->pid, SIGTERM);
            for (int i = 0; i < 20; ++i) {
                int status = 0;
                pid_t r = waitpid(t->pid, &status, WNOHANG);
                if (r == t->pid) { t->pid = -1; break; }
                const struct timespec ts = { .tv_sec = 0, .tv_nsec = 10 * 1000 * 1000 };
                nanosleep(&ts, nullptr);
            }
            if (t->pid > 0) { kill(t->pid, SIGKILL); waitpid(t->pid, nullptr, 0); }
        }
    }
    close_fd(&t->out_fd);
    close_fd(&t->err_fd);
    free(t->rbuf);
    free(t->ebuf);
    free(t);
}

/* Drain whatever is available on stderr and dispatch complete lines. */
static void drain_stderr(stdio_transport_t* t) {
    if (t->err_fd < 0) return;
    for (;;) {
        if (t->elen + 512 > t->ecap) {
            size_t nc = t->ecap * 2;
            t->ebuf = (char*)realloc(t->ebuf, nc);
            assert(t->ebuf);
            t->ecap = nc;
        }
        ssize_t r = read(t->err_fd, t->ebuf + t->elen, t->ecap - t->elen);
        if (r > 0) {
            t->elen += (size_t)r;
            continue;
        }
        if (r == 0) { close_fd(&t->err_fd); break; }
        if (errno == EINTR) continue;
        break;  /* EAGAIN */
    }
    /* Dispatch complete lines */
    size_t start = 0;
    for (size_t i = 0; i < t->elen; ++i) {
        if (t->ebuf[i] == '\n') {
            size_t n = i - start;
            if (t->hooks.on_server_log) {
                t->hooks.on_server_log(t->hooks.on_server_log_ud,
                                       t->ebuf + start, n);
            }
            start = i + 1;
        }
    }
    if (start > 0) {
        memmove(t->ebuf, t->ebuf + start, t->elen - start);
        t->elen -= start;
    }
}

static mcp_status_t stdio_send(mcp_transport_t* base, const char* bytes, size_t n) {
    assert(base && bytes);
    stdio_transport_t* t = (stdio_transport_t*)base;
    for (size_t i = 0; i < n; ++i) {
        assert(bytes[i] != '\n' && "MCP: embedded newline in outgoing message");
    }
    if (t->in_fd < 0) return MCP_ERR_CLOSED;

    size_t off = 0;
    while (off < n) {
        ssize_t w = write(t->in_fd, bytes + off, n - off);
        if (w > 0) { off += (size_t)w; continue; }
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && errno == EPIPE)  return MCP_ERR_CLOSED;
        return MCP_ERR_IO;
    }
    /* Terminator */
    for (;;) {
        ssize_t w = write(t->in_fd, "\n", 1);
        if (w == 1) break;
        if (w < 0 && errno == EINTR) continue;
        if (w < 0 && errno == EPIPE)  return MCP_ERR_CLOSED;
        return MCP_ERR_IO;
    }
    return MCP_OK;
}

static mcp_status_t stdio_recv(mcp_transport_t* base, char** out_line, size_t* out_len) {
    assert(base && out_line && out_len);
    stdio_transport_t* t = (stdio_transport_t*)base;
    *out_line = nullptr;
    *out_len  = 0;

    for (;;) {
        /* Look for a newline in the buffer */
        for (size_t i = 0; i < t->rlen; ++i) {
            if (t->rbuf[i] == '\n') {
                size_t n = i;
                char*  line = (char*)malloc(n + 1);
                assert(line);
                memcpy(line, t->rbuf, n);
                line[n] = '\0';
                memmove(t->rbuf, t->rbuf + i + 1, t->rlen - i - 1);
                t->rlen -= (i + 1);
                *out_line = line;
                *out_len  = n;
                drain_stderr(t);
                return MCP_OK;
            }
        }
        if (t->eof) {
            if (t->rlen > 0) {
                /* Tail without newline: treat as a final line. */
                char* line = (char*)malloc(t->rlen + 1);
                assert(line);
                memcpy(line, t->rbuf, t->rlen);
                line[t->rlen] = '\0';
                *out_line = line;
                *out_len  = t->rlen;
                t->rlen   = 0;
                return MCP_OK;
            }
            return MCP_ERR_CLOSED;
        }
        /* Block on stdout, but also poll stderr so it stays drained. */
        struct pollfd pfd[2];
        nfds_t nfds = 0;
        pfd[nfds++] = (struct pollfd){ .fd = t->out_fd, .events = POLLIN };
        if (t->err_fd >= 0)
            pfd[nfds++] = (struct pollfd){ .fd = t->err_fd, .events = POLLIN };
        int pr = poll(pfd, nfds, -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            return MCP_ERR_IO;
        }
        if (nfds > 1 && (pfd[1].revents & (POLLIN | POLLHUP))) drain_stderr(t);
        if (pfd[0].revents & POLLIN) {
            if (t->rlen + 4096 > t->rcap) {
                size_t nc = t->rcap * 2;
                t->rbuf = (char*)realloc(t->rbuf, nc);
                assert(t->rbuf);
                t->rcap = nc;
            }
            ssize_t r = read(t->out_fd, t->rbuf + t->rlen, t->rcap - t->rlen);
            if (r > 0) { t->rlen += (size_t)r; continue; }
            if (r == 0) { t->eof = true; continue; }
            if (errno == EINTR) continue;
            return MCP_ERR_IO;
        }
        if (pfd[0].revents & POLLHUP) {
            t->eof = true;
            continue;
        }
    }
}
