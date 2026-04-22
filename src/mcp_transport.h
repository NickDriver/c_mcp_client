/* Internal transport interface. A transport is a bidirectional stream of
 * newline-delimited JSON messages. Implementations plug in via the vtable;
 * the concrete struct must have `struct mcp_transport` as its first member. */
#ifndef MCP_TRANSPORT_H
#define MCP_TRANSPORT_H

#include "mcp/mcp.h"

typedef struct mcp_transport mcp_transport_t;

struct mcp_transport {
    /* Send one message. `bytes` must not contain embedded newlines. The
     * transport is responsible for framing (e.g. adding LF on stdio,
     * wrapping in an HTTP POST body for HTTP). */
    mcp_status_t (*vt_send)(mcp_transport_t*, const char*, size_t);

    /* Receive one complete message. On success *out_line is a malloc'ed
     * NUL-terminated buffer; *out_len is its byte length (no trailing LF).
     * Caller frees. */
    mcp_status_t (*vt_recv)(mcp_transport_t*, char**, size_t*);

    /* Called by the client when the protocol version is settled, so the
     * transport can wire it into subsequent requests (HTTP needs this in
     * the MCP-Protocol-Version header). May be NULL. */
    void (*vt_set_protocol_version)(mcp_transport_t*, const char*);

    /* Destroy this transport. */
    void (*vt_destroy)(mcp_transport_t*);
};

typedef struct {
    void (*on_server_log)(void* ud, const char* line, size_t len);
    void*  on_server_log_ud;
} mcp_transport_hooks_t;

[[nodiscard]] mcp_transport_t* mcp_transport_stdio_spawn(
    const char* const* argv,
    const char* const* env,
    const mcp_transport_hooks_t* hooks);

/* HTTP Streamable transport. url must be http://host[:port]/path.
 * `extra_headers` is an optional NULL-terminated array of literal header
 * lines ("Name: value"), used for auth etc. */
[[nodiscard]] mcp_transport_t* mcp_transport_http_open(
    const char* url,
    const char* const* extra_headers);

/* Polymorphic wrappers. */
static inline mcp_status_t mcp_transport_send(mcp_transport_t* t, const char* b, size_t n) {
    return t->vt_send(t, b, n);
}
static inline mcp_status_t mcp_transport_recv(mcp_transport_t* t, char** l, size_t* n) {
    return t->vt_recv(t, l, n);
}
static inline void mcp_transport_set_protocol_version(mcp_transport_t* t, const char* v) {
    if (t->vt_set_protocol_version) t->vt_set_protocol_version(t, v);
}
static inline void mcp_transport_destroy(mcp_transport_t* t) {
    if (t) t->vt_destroy(t);
}

#endif
