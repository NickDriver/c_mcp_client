/*
 * Internal TLS abstraction. Only one backend (OpenSSL) is implemented.
 * The whole module is compiled only when MCP_WITH_TLS is defined.
 *
 * The handle owns the underlying file descriptor: a successful
 * mcp_tls_client_connect() transfers ownership, and mcp_tls_destroy()
 * closes both the TLS session and the fd.
 */
#ifndef MCP_TLS_H
#define MCP_TLS_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

typedef struct mcp_tls mcp_tls_t;

/* Wrap an already-connected TCP fd in a client-mode TLS session.
 * `hostname` is used for SNI and certificate verification.
 * Returns NULL on any failure (handshake, verification, alloc).
 * On success, takes ownership of `fd`. */
mcp_tls_t* mcp_tls_client_connect(int fd, const char* hostname);

/* Close the TLS session and the underlying fd. Safe on NULL. */
void mcp_tls_destroy(mcp_tls_t* t);

/* Behaves like write(2)/read(2): returns bytes moved, 0 on clean shutdown,
 * -1 on error. Partial short reads/writes are possible; callers must loop. */
ssize_t mcp_tls_write(mcp_tls_t* t, const void* buf, size_t n);
ssize_t mcp_tls_read (mcp_tls_t* t, void* buf, size_t n);

#endif
