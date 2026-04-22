/*
 * OpenSSL-backed TLS for the HTTP transport.
 *
 * One process-wide SSL_CTX is lazily created (pthread mutex guarded) and
 * reused across connections. We enable default CA verification, TLS 1.2+,
 * and SNI/hostname verification. No client certificates.
 */
#include "mcp_tls.h"

#include <assert.h>
#include <errno.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <openssl/err.h>
#include <openssl/ssl.h>
#include <openssl/x509v3.h>

struct mcp_tls {
    SSL* ssl;
    int  fd;  /* owned */
};

static pthread_mutex_t g_ctx_mu = PTHREAD_MUTEX_INITIALIZER;
static SSL_CTX*        g_ctx;

static SSL_CTX* get_ctx(void) {
    pthread_mutex_lock(&g_ctx_mu);
    if (!g_ctx) {
        /* OPENSSL_init_ssl() is idempotent and thread-safe. */
        OPENSSL_init_ssl(OPENSSL_INIT_LOAD_SSL_STRINGS | OPENSSL_INIT_LOAD_CRYPTO_STRINGS, nullptr);
        SSL_CTX* ctx = SSL_CTX_new(TLS_client_method());
        if (ctx) {
            SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
            SSL_CTX_set_verify(ctx, SSL_VERIFY_PEER, nullptr);
            if (SSL_CTX_set_default_verify_paths(ctx) != 1) {
                /* Not fatal in every environment, but weak verification if
                 * no CA roots were loaded. We still keep going and let the
                 * per-connection verification fail if the chain is bad. */
            }
        }
        g_ctx = ctx;
    }
    pthread_mutex_unlock(&g_ctx_mu);
    return g_ctx;
}

mcp_tls_t* mcp_tls_client_connect(int fd, const char* hostname) {
    assert(fd >= 0 && hostname);

    SSL_CTX* ctx = get_ctx();
    if (!ctx) return nullptr;

    SSL* ssl = SSL_new(ctx);
    if (!ssl) return nullptr;

    /* SNI */
    if (SSL_set_tlsext_host_name(ssl, hostname) != 1) goto fail;

    /* Hostname verification against peer certificate. */
    SSL_set_hostflags(ssl, X509_CHECK_FLAG_NO_PARTIAL_WILDCARDS);
    if (SSL_set1_host(ssl, hostname) != 1) goto fail;

    if (SSL_set_fd(ssl, fd) != 1) goto fail;

    int r = SSL_connect(ssl);
    if (r != 1) goto fail;

    mcp_tls_t* t = (mcp_tls_t*)calloc(1, sizeof *t);
    assert(t);
    t->ssl = ssl;
    t->fd  = fd;
    return t;

fail:
    SSL_free(ssl);
    return nullptr;
}

void mcp_tls_destroy(mcp_tls_t* t) {
    if (!t) return;
    if (t->ssl) {
        /* Best-effort close_notify. We don't loop on WANT_READ/WRITE; the
         * fd is about to go. */
        (void)SSL_shutdown(t->ssl);
        SSL_free(t->ssl);
    }
    if (t->fd >= 0) close(t->fd);
    free(t);
}

ssize_t mcp_tls_write(mcp_tls_t* t, const void* buf, size_t n) {
    assert(t && t->ssl);
    if (n == 0) return 0;
    int r = SSL_write(t->ssl, buf, (int)n);
    if (r > 0) return r;
    int err = SSL_get_error(t->ssl, r);
    if (err == SSL_ERROR_ZERO_RETURN) return 0;
    if (err == SSL_ERROR_SYSCALL && errno == EINTR) { errno = EINTR; return -1; }
    return -1;
}

ssize_t mcp_tls_read(mcp_tls_t* t, void* buf, size_t n) {
    assert(t && t->ssl);
    if (n == 0) return 0;
    int r = SSL_read(t->ssl, buf, (int)n);
    if (r > 0) return r;
    int err = SSL_get_error(t->ssl, r);
    if (err == SSL_ERROR_ZERO_RETURN) return 0;   /* clean close */
    if (err == SSL_ERROR_SYSCALL && r == 0) return 0; /* truncated but harmless here */
    if (err == SSL_ERROR_SYSCALL && errno == EINTR) { errno = EINTR; return -1; }
    return -1;
}
