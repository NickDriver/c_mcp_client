/*
 * Streamable HTTP transport for MCP (client side).
 *
 * One HTTP/1.1 POST per send(). The response is parsed into zero or more
 * JSON-RPC messages that are queued and drained by subsequent recv() calls:
 *   - Content-Type: application/json            -> exactly one message
 *   - Content-Type: text/event-stream           -> one message per "data:" event
 *   - HTTP 202 Accepted (notification/response) -> zero messages
 *
 * Session id handling: if the server emits `Mcp-Session-Id` on the initialize
 * response, we capture it and echo it on every subsequent request. Once the
 * protocol version is known, we also send `MCP-Protocol-Version`.
 *
 * TLS: when compiled with MCP_WITH_TLS, https:// URLs are supported via
 * mcp_tls (OpenSSL). Otherwise https:// is rejected at open() time.
 */
#include "mcp_transport.h"

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <netdb.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#ifdef MCP_WITH_TLS
#  include "mcp_tls.h"
#endif

/* ========================================================================= */
/* Small helpers                                                             */
/* ========================================================================= */

static char* xstrdup(const char* s) {
    size_t n = strlen(s);
    char*  p = (char*)malloc(n + 1);
    assert(p);
    memcpy(p, s, n + 1);
    return p;
}

/* Case-insensitive prefix match; returns nullptr or pointer after match. */
static const char* istartswith(const char* hay, const char* needle) {
    while (*needle) {
        if (!*hay) return nullptr;
        if (tolower((unsigned char)*hay) != tolower((unsigned char)*needle)) return nullptr;
        ++hay; ++needle;
    }
    return hay;
}

/* ========================================================================= */
/* URL parsing                                                               */
/* ========================================================================= */

typedef struct {
    char* host;
    char* port;     /* always present; defaulted to "80" (http) or "443" (https) */
    char* path;     /* always starts with '/' */
    bool  is_https; /* true for https:// URLs */
} parsed_url_t;

static bool parse_url(const char* url, parsed_url_t* out) {
    memset(out, 0, sizeof *out);
    const char* p = url;
    const char* default_port;
    if (strncasecmp(p, "https://", 8) == 0) {
        p += 8;
        out->is_https = true;
        default_port = "443";
    } else if (strncasecmp(p, "http://", 7) == 0) {
        p += 7;
        out->is_https = false;
        default_port = "80";
    } else {
        return false;
    }

    const char* host_end = p;
    while (*host_end && *host_end != ':' && *host_end != '/') ++host_end;
    if (host_end == p) return false;
    out->host = (char*)malloc((size_t)(host_end - p) + 1);
    assert(out->host);
    memcpy(out->host, p, (size_t)(host_end - p));
    out->host[host_end - p] = '\0';

    const char* path_start = host_end;
    if (*host_end == ':') {
        const char* port_end = host_end + 1;
        while (*port_end && *port_end != '/') ++port_end;
        out->port = (char*)malloc((size_t)(port_end - host_end - 1) + 1);
        assert(out->port);
        memcpy(out->port, host_end + 1, (size_t)(port_end - host_end - 1));
        out->port[port_end - host_end - 1] = '\0';
        path_start = port_end;
    } else {
        out->port = xstrdup(default_port);
    }

    out->path = xstrdup(*path_start ? path_start : "/");
    return true;
}

static void free_url(parsed_url_t* u) {
    free(u->host); free(u->port); free(u->path);
    memset(u, 0, sizeof *u);
}

/* ========================================================================= */
/* Byte buffer                                                               */
/* ========================================================================= */

typedef struct {
    char*  data;
    size_t len;
    size_t cap;
} bbuf_t;

static void bbuf_init(bbuf_t* b) {
    b->cap = 256;
    b->len = 0;
    b->data = (char*)malloc(b->cap);
    assert(b->data);
    b->data[0] = '\0';
}

static void bbuf_free(bbuf_t* b) { free(b->data); b->data = nullptr; b->len = b->cap = 0; }

static void bbuf_reserve(bbuf_t* b, size_t extra) {
    if (b->len + extra + 1 <= b->cap) return;
    size_t nc = b->cap ? b->cap : 256;
    while (b->len + extra + 1 > nc) nc *= 2;
    b->data = (char*)realloc(b->data, nc);
    assert(b->data);
    b->cap = nc;
}

static void bbuf_append(bbuf_t* b, const char* s, size_t n) {
    bbuf_reserve(b, n);
    memcpy(b->data + b->len, s, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void bbuf_append_str(bbuf_t* b, const char* s) { bbuf_append(b, s, strlen(s)); }

/* ========================================================================= */
/* Transport struct                                                          */
/* ========================================================================= */

typedef struct {
    struct mcp_transport base;

    parsed_url_t url;
    char**       extra_headers;   /* owned, NULL-terminated */
    char*        session_id;      /* owned, or NULL */
    char*        protocol_version;/* owned, or NULL */

    /* Queue of pending received messages (FIFO). */
    char**  q;
    size_t* q_lens;
    size_t  q_head;
    size_t  q_len;
    size_t  q_cap;
} http_transport_t;

static mcp_status_t http_send   (mcp_transport_t*, const char*, size_t);
static mcp_status_t http_recv   (mcp_transport_t*, char**, size_t*);
static void         http_set_pv (mcp_transport_t*, const char*);
static void         http_destroy(mcp_transport_t*);

static void queue_push(http_transport_t* t, char* msg, size_t n) {
    if (t->q_head + t->q_len >= t->q_cap) {
        if (t->q_head > 0) {
            memmove(t->q,      t->q + t->q_head,      t->q_len * sizeof *t->q);
            memmove(t->q_lens, t->q_lens + t->q_head, t->q_len * sizeof *t->q_lens);
            t->q_head = 0;
        } else {
            size_t nc = t->q_cap ? t->q_cap * 2 : 8;
            t->q      = (char**)realloc(t->q,      nc * sizeof *t->q);
            t->q_lens = (size_t*)realloc(t->q_lens, nc * sizeof *t->q_lens);
            assert(t->q && t->q_lens);
            t->q_cap = nc;
        }
    }
    t->q[t->q_head + t->q_len]      = msg;
    t->q_lens[t->q_head + t->q_len] = n;
    t->q_len++;
}

static bool queue_pop(http_transport_t* t, char** out, size_t* out_len) {
    if (t->q_len == 0) return false;
    *out     = t->q[t->q_head];
    *out_len = t->q_lens[t->q_head];
    t->q_head++;
    t->q_len--;
    return true;
}

mcp_transport_t* mcp_transport_http_open(const char* url,
                                         const char* const* extra_headers) {
    assert(url);
    http_transport_t* t = (http_transport_t*)calloc(1, sizeof *t);
    assert(t);
    t->base.vt_send = http_send;
    t->base.vt_recv = http_recv;
    t->base.vt_destroy = http_destroy;
    t->base.vt_set_protocol_version = http_set_pv;

    if (!parse_url(url, &t->url)) {
        free(t);
        return nullptr;
    }
#ifndef MCP_WITH_TLS
    if (t->url.is_https) {
        fprintf(stderr, "mcp: https:// not supported — rebuild with -DMCP_WITH_TLS=ON\n");
        free_url(&t->url);
        free(t);
        return nullptr;
    }
#endif
    if (extra_headers) {
        size_t n = 0;
        while (extra_headers[n]) n++;
        t->extra_headers = (char**)calloc(n + 1, sizeof *t->extra_headers);
        assert(t->extra_headers);
        for (size_t i = 0; i < n; ++i) t->extra_headers[i] = xstrdup(extra_headers[i]);
    }
    return (mcp_transport_t*)t;
}

static void http_destroy(mcp_transport_t* base) {
    if (!base) return;
    http_transport_t* t = (http_transport_t*)base;
    free_url(&t->url);
    if (t->extra_headers) {
        for (size_t i = 0; t->extra_headers[i]; ++i) free(t->extra_headers[i]);
        free(t->extra_headers);
    }
    free(t->session_id);
    free(t->protocol_version);
    for (size_t i = 0; i < t->q_len; ++i) free(t->q[t->q_head + i]);
    free(t->q);
    free(t->q_lens);
    free(t);
}

static void http_set_pv(mcp_transport_t* base, const char* v) {
    http_transport_t* t = (http_transport_t*)base;
    free(t->protocol_version);
    t->protocol_version = v ? xstrdup(v) : nullptr;
}

/* ========================================================================= */
/* Minimal HTTP/1.1 client                                                   */
/* ========================================================================= */

/* A connection is either a raw TCP fd or a TLS session wrapping that fd.
 * The conn_* helpers route reads/writes through whichever is in use. */
typedef struct {
    int fd;  /* -1 when owned by a TLS session */
#ifdef MCP_WITH_TLS
    mcp_tls_t* tls;
#endif
} http_conn_t;

static int tcp_connect(const char* host, const char* port) {
    struct addrinfo hints = { .ai_socktype = SOCK_STREAM, .ai_family = AF_UNSPEC };
    struct addrinfo* res  = nullptr;
    int gai = getaddrinfo(host, port, &hints, &res);
    if (gai != 0) return -1;
    int fd = -1;
    for (struct addrinfo* ai = res; ai; ai = ai->ai_next) {
        fd = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (fd < 0) continue;
        if (connect(fd, ai->ai_addr, ai->ai_addrlen) == 0) break;
        close(fd);
        fd = -1;
    }
    freeaddrinfo(res);
    return fd;
}

static bool conn_open(http_conn_t* c, const parsed_url_t* url) {
    memset(c, 0, sizeof *c);
    c->fd = tcp_connect(url->host, url->port);
    if (c->fd < 0) return false;

    if (url->is_https) {
#ifdef MCP_WITH_TLS
        c->tls = mcp_tls_client_connect(c->fd, url->host);
        if (!c->tls) {
            close(c->fd);
            c->fd = -1;
            return false;
        }
        /* TLS owns the fd now. */
        c->fd = -1;
        return true;
#else
        close(c->fd);
        c->fd = -1;
        return false;
#endif
    }
    return true;
}

static void conn_close(http_conn_t* c) {
#ifdef MCP_WITH_TLS
    if (c->tls) { mcp_tls_destroy(c->tls); c->tls = nullptr; return; }
#endif
    if (c->fd >= 0) { close(c->fd); c->fd = -1; }
}

static mcp_status_t conn_write_all(http_conn_t* c, const char* buf, size_t n) {
    size_t off = 0;
    while (off < n) {
        ssize_t w;
#ifdef MCP_WITH_TLS
        if (c->tls) w = mcp_tls_write(c->tls, buf + off, n - off);
        else
#endif
            w = send(c->fd, buf + off, n - off, 0);
        if (w > 0) { off += (size_t)w; continue; }
        if (w < 0 && errno == EINTR) continue;
        return MCP_ERR_IO;
    }
    return MCP_OK;
}

/* Read until the peer closes. Returns MCP_OK with bbuf populated. */
static mcp_status_t conn_read_until_close(http_conn_t* c, bbuf_t* out) {
    for (;;) {
        bbuf_reserve(out, 4096);
        ssize_t r;
#ifdef MCP_WITH_TLS
        if (c->tls) r = mcp_tls_read(c->tls, out->data + out->len, out->cap - out->len - 1);
        else
#endif
            r = recv(c->fd, out->data + out->len, out->cap - out->len - 1, 0);
        if (r > 0) { out->len += (size_t)r; out->data[out->len] = '\0'; continue; }
        if (r == 0) return MCP_OK;
        if (errno == EINTR) continue;
        return MCP_ERR_IO;
    }
}

static void conn_shutdown_write(http_conn_t* c) {
#ifdef MCP_WITH_TLS
    /* TLS has no half-close; just wait for the server to close after it
     * finishes sending. Connection: close ensures it will. */
    if (c->tls) return;
#endif
    if (c->fd >= 0) shutdown(c->fd, SHUT_WR);
}

/* Build the request line + headers. Body is sent separately. */
static void build_request(http_transport_t* t, size_t body_len, bbuf_t* req) {
    bbuf_append_str(req, "POST ");
    bbuf_append_str(req, t->url.path);
    bbuf_append_str(req, " HTTP/1.1\r\n");
    bbuf_append_str(req, "Host: ");
    bbuf_append_str(req, t->url.host);
    if (strcmp(t->url.port, "80") != 0) {
        bbuf_append_str(req, ":");
        bbuf_append_str(req, t->url.port);
    }
    bbuf_append_str(req, "\r\n");
    bbuf_append_str(req, "User-Agent: c_mcp_client/0.1\r\n");
    bbuf_append_str(req, "Accept: application/json, text/event-stream\r\n");
    bbuf_append_str(req, "Content-Type: application/json\r\n");
    bbuf_append_str(req, "Connection: close\r\n");

    char lenbuf[64];
    int  k = snprintf(lenbuf, sizeof lenbuf, "Content-Length: %zu\r\n", body_len);
    assert(k > 0);
    bbuf_append(req, lenbuf, (size_t)k);

    if (t->session_id) {
        bbuf_append_str(req, "Mcp-Session-Id: ");
        bbuf_append_str(req, t->session_id);
        bbuf_append_str(req, "\r\n");
    }
    if (t->protocol_version) {
        bbuf_append_str(req, "MCP-Protocol-Version: ");
        bbuf_append_str(req, t->protocol_version);
        bbuf_append_str(req, "\r\n");
    }
    if (t->extra_headers) {
        for (size_t i = 0; t->extra_headers[i]; ++i) {
            bbuf_append_str(req, t->extra_headers[i]);
            bbuf_append_str(req, "\r\n");
        }
    }
    bbuf_append_str(req, "\r\n");
}

/* Parse status line "HTTP/1.1 NNN reason". Returns code, or -1 on error. */
static int parse_status(const char* line, size_t len) {
    if (len < 12) return -1;
    if (memcmp(line, "HTTP/1.", 7) != 0) return -1;
    const char* p = (const char*)memchr(line, ' ', len);
    if (!p) return -1;
    p++;
    int code = 0;
    while (p < line + len && isdigit((unsigned char)*p)) {
        code = code * 10 + (*p - '0');
        ++p;
    }
    return code;
}

/* ========================================================================= */
/* SSE parsing                                                               */
/* ========================================================================= */

/* Given a full SSE body, dispatch each event's "data:" payload as a queued
 * message. Per the SSE spec, multi-line data fields are joined with '\n';
 * we strip a single leading space after each "data:". */
static void ingest_sse(http_transport_t* t, const char* body, size_t len) {
    /* Walk line by line. Lines separated by \n (optional preceding \r). */
    size_t i = 0;
    bbuf_t data; bbuf_init(&data);

    while (i <= len) {
        /* Find end of line */
        size_t j = i;
        while (j < len && body[j] != '\n') ++j;
        size_t line_end = j;
        if (line_end > i && body[line_end - 1] == '\r') line_end--;

        size_t line_len = line_end - i;
        if (line_len == 0) {
            /* Blank line -> dispatch event */
            if (data.len > 0) {
                char* msg = (char*)malloc(data.len + 1);
                assert(msg);
                memcpy(msg, data.data, data.len);
                msg[data.len] = '\0';
                queue_push(t, msg, data.len);
                data.len = 0;
                data.data[0] = '\0';
            }
        } else if (body[i] == ':') {
            /* comment, ignore */
        } else {
            /* field: value */
            size_t colon = i;
            while (colon < line_end && body[colon] != ':') ++colon;
            size_t name_len = colon - i;
            size_t vstart = colon;
            if (vstart < line_end && body[vstart] == ':') vstart++;
            if (vstart < line_end && body[vstart] == ' ') vstart++;
            size_t vlen = line_end - vstart;

            if (name_len == 4 && memcmp(body + i, "data", 4) == 0) {
                if (data.len > 0) bbuf_append(&data, "\n", 1);
                bbuf_append(&data, body + vstart, vlen);
            }
            /* id:, event:, retry: ignored for MCP client purposes */
        }

        if (j >= len) break;
        i = j + 1;
    }

    /* Trailing event without closing blank line */
    if (data.len > 0) {
        char* msg = (char*)malloc(data.len + 1);
        assert(msg);
        memcpy(msg, data.data, data.len);
        msg[data.len] = '\0';
        queue_push(t, msg, data.len);
    }
    bbuf_free(&data);
}

/* ========================================================================= */
/* Chunked transfer decoding                                                 */
/* ========================================================================= */

/* Decode a chunked body in-place. Returns new length or -1 on error. */
static ssize_t decode_chunked(char* buf, size_t len) {
    size_t in = 0, out = 0;
    while (in < len) {
        /* Read hex size */
        size_t line_end = in;
        while (line_end < len && buf[line_end] != '\n') ++line_end;
        if (line_end >= len) return -1;
        size_t end = line_end;
        if (end > in && buf[end - 1] == '\r') end--;
        /* Find ';' trailing extension (ignore) */
        size_t hex_end = in;
        while (hex_end < end && buf[hex_end] != ';') ++hex_end;
        size_t chunk_size = 0;
        for (size_t i = in; i < hex_end; ++i) {
            char c = buf[i];
            size_t d;
            if      (c >= '0' && c <= '9') d = (size_t)(c - '0');
            else if (c >= 'a' && c <= 'f') d = (size_t)(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') d = (size_t)(c - 'A' + 10);
            else return -1;
            chunk_size = (chunk_size << 4) | d;
        }
        in = line_end + 1;
        if (chunk_size == 0) break;  /* last chunk; ignore trailers */
        if (in + chunk_size > len) return -1;
        memmove(buf + out, buf + in, chunk_size);
        out += chunk_size;
        in  += chunk_size;
        /* trailing CRLF */
        if (in < len && buf[in] == '\r') in++;
        if (in < len && buf[in] == '\n') in++;
    }
    return (ssize_t)out;
}

/* ========================================================================= */
/* send()                                                                    */
/* ========================================================================= */

static mcp_status_t http_send(mcp_transport_t* base, const char* bytes, size_t n) {
    http_transport_t* t = (http_transport_t*)base;

    /* Open a fresh connection per request. We send "Connection: close" so
     * the server hangs up after the response; keep-alive isn't required. */
    http_conn_t conn;
    if (!conn_open(&conn, &t->url)) return MCP_ERR_IO;

    bbuf_t req; bbuf_init(&req);
    build_request(t, n, &req);

    mcp_status_t rc = conn_write_all(&conn, req.data, req.len);
    bbuf_free(&req);
    if (rc == MCP_OK) rc = conn_write_all(&conn, bytes, n);
    if (rc != MCP_OK) { conn_close(&conn); return rc; }

    /* Signal end-of-request to the server (TCP half-close for plain HTTP). */
    conn_shutdown_write(&conn);

    /* Read entire response. */
    bbuf_t resp; bbuf_init(&resp);
    rc = conn_read_until_close(&conn, &resp);
    conn_close(&conn);
    if (rc != MCP_OK) { bbuf_free(&resp); return rc; }

    /* Locate header/body split. */
    char* hdr_end = nullptr;
    for (size_t i = 0; i + 3 < resp.len; ++i) {
        if (resp.data[i] == '\r' && resp.data[i+1] == '\n' &&
            resp.data[i+2] == '\r' && resp.data[i+3] == '\n') {
            hdr_end = resp.data + i;
            break;
        }
    }
    if (!hdr_end) { bbuf_free(&resp); return MCP_ERR_PROTOCOL; }
    *hdr_end = '\0';
    size_t header_bytes = (size_t)(hdr_end - resp.data);
    char*  body         = hdr_end + 4;
    size_t body_len     = resp.len - header_bytes - 4;

    /* Status line */
    char* end_of_status = strstr(resp.data, "\r\n");
    if (!end_of_status) { bbuf_free(&resp); return MCP_ERR_PROTOCOL; }
    int status = parse_status(resp.data, (size_t)(end_of_status - resp.data));
    if (status < 0) { bbuf_free(&resp); return MCP_ERR_PROTOCOL; }

    /* Walk headers */
    char*  content_type    = nullptr;
    bool   chunked         = false;
    size_t content_length  = 0;
    bool   have_len        = false;
    {
        char* line = end_of_status + 2;
        while (line < hdr_end) {
            char* next = strstr(line, "\r\n");
            if (!next) break;
            *next = '\0';
            /* parse header */
            const char* v;
            if ((v = istartswith(line, "Content-Type:")) != nullptr) {
                while (*v == ' ') ++v;
                free(content_type);
                /* truncate at ';' */
                const char* semi = strchr(v, ';');
                size_t vn = semi ? (size_t)(semi - v) : strlen(v);
                while (vn > 0 && (v[vn-1] == ' ' || v[vn-1] == '\t')) vn--;
                content_type = (char*)malloc(vn + 1);
                assert(content_type);
                memcpy(content_type, v, vn);
                content_type[vn] = '\0';
            } else if ((v = istartswith(line, "Transfer-Encoding:")) != nullptr) {
                while (*v == ' ') ++v;
                if (strcasecmp(v, "chunked") == 0) chunked = true;
            } else if ((v = istartswith(line, "Content-Length:")) != nullptr) {
                while (*v == ' ') ++v;
                content_length = (size_t)strtoul(v, nullptr, 10);
                have_len = true;
            } else if ((v = istartswith(line, "Mcp-Session-Id:")) != nullptr) {
                while (*v == ' ') ++v;
                free(t->session_id);
                t->session_id = xstrdup(v);
            }
            line = next + 2;
        }
    }

    /* If chunked, decode body in-place. */
    if (chunked) {
        ssize_t new_len = decode_chunked(body, body_len);
        if (new_len < 0) { free(content_type); bbuf_free(&resp); return MCP_ERR_PROTOCOL; }
        body_len = (size_t)new_len;
    } else if (have_len) {
        if (content_length < body_len) body_len = content_length;
    }

    mcp_status_t final_rc = MCP_OK;
    if (status == 202) {
        /* Accepted, no body expected. */
    } else if (status >= 200 && status < 300) {
        if (content_type && strcasecmp(content_type, "text/event-stream") == 0) {
            ingest_sse(t, body, body_len);
        } else {
            /* Treat as a single JSON message. */
            char* msg = (char*)malloc(body_len + 1);
            assert(msg);
            memcpy(msg, body, body_len);
            msg[body_len] = '\0';
            queue_push(t, msg, body_len);
        }
    } else {
        /* HTTP error; surface as I/O error. The RPC layer will see an
         * empty queue on recv() and fail there; provide a clearer log. */
        fprintf(stderr, "mcp: HTTP %d from server\n", status);
        final_rc = MCP_ERR_IO;
    }

    free(content_type);
    bbuf_free(&resp);
    return final_rc;
}

/* ========================================================================= */
/* recv()                                                                    */
/* ========================================================================= */

static mcp_status_t http_recv(mcp_transport_t* base, char** out_line, size_t* out_len) {
    http_transport_t* t = (http_transport_t*)base;
    assert(out_line && out_len);
    if (queue_pop(t, out_line, out_len)) return MCP_OK;
    return MCP_ERR_CLOSED;
}
