/*
 * MCP client protocol engine.
 *
 * Synchronous JSON-RPC 2.0 over stdio. Every request/response pair blocks
 * until the server replies with the matching id. Notifications arriving
 * while we wait are discarded (a future revision can surface them via a
 * callback).
 */
#include "mcp/mcp.h"
#include "mcp_json.h"
#include "mcp_transport.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct mcp_client {
    mcp_transport_t* transport;

    char* client_name;
    char* client_version;

    /* Set after initialize() */
    bool   initialized;
    char*  protocol_version;
    char*  server_name;
    char*  server_version;
    mcp_json_t* server_capabilities;

    /* Monotonically-increasing JSON-RPC id. */
    int64_t next_id;

    /* Last server-reported error (valid after an MCP_ERR_RPC return). */
    int   last_rpc_code;
    char* last_rpc_message;
};

const char* mcp_status_str(mcp_status_t s) {
    switch (s) {
    case MCP_OK:                     return "ok";
    case MCP_ERR_INVAL:              return "invalid argument";
    case MCP_ERR_NOMEM:              return "out of memory";
    case MCP_ERR_IO:                 return "I/O error";
    case MCP_ERR_PARSE:              return "malformed JSON";
    case MCP_ERR_PROTOCOL:           return "protocol violation";
    case MCP_ERR_RPC:                return "server error";
    case MCP_ERR_CLOSED:             return "transport closed";
    case MCP_ERR_NOT_INITIALIZED:    return "client not initialized";
    case MCP_ERR_ALREADY_INIT:       return "client already initialized";
    case MCP_ERR_INCOMPAT_VERSION:   return "incompatible protocol version";
    }
    return "unknown";
}

/* ------------------------------------------------------------------------- */
/* Lifecycle                                                                 */
/* ------------------------------------------------------------------------- */

mcp_client_t* mcp_client_create(const mcp_client_config_t* cfg) {
    if (!cfg) return nullptr;
    if (!cfg->client_name || !cfg->client_version) return nullptr;

    mcp_transport_t* t = nullptr;
    switch (cfg->transport) {
    case MCP_TRANSPORT_STDIO: {
        if (!cfg->stdio.argv || !cfg->stdio.argv[0]) return nullptr;
        mcp_transport_hooks_t hooks = {
            .on_server_log    = cfg->on_server_log,
            .on_server_log_ud = cfg->on_server_log_ud,
        };
        t = mcp_transport_stdio_spawn(cfg->stdio.argv, cfg->stdio.env, &hooks);
        break;
    }
    case MCP_TRANSPORT_HTTP: {
        if (!cfg->http.url) return nullptr;
        t = mcp_transport_http_open(cfg->http.url, cfg->http.headers);
        break;
    }
    default:
        return nullptr;
    }
    if (!t) return nullptr;

    mcp_client_t* c = (mcp_client_t*)calloc(1, sizeof *c);
    assert(c);
    c->transport      = t;
    c->client_name    = strdup(cfg->client_name);
    c->client_version = strdup(cfg->client_version);
    assert(c->client_name && c->client_version);
    c->next_id = 1;
    return c;
}

void mcp_client_destroy(mcp_client_t* c) {
    if (!c) return;
    mcp_transport_destroy(c->transport);
    free(c->client_name);
    free(c->client_version);
    free(c->protocol_version);
    free(c->server_name);
    free(c->server_version);
    mcp_json_free(c->server_capabilities);
    free(c->last_rpc_message);
    free(c);
}

const char* mcp_client_protocol_version(const mcp_client_t* c) {
    assert(c);
    return c->protocol_version ? c->protocol_version : "";
}

const char* mcp_client_server_name(const mcp_client_t* c) {
    assert(c);
    return c->server_name;
}
const char* mcp_client_server_version(const mcp_client_t* c) {
    assert(c);
    return c->server_version;
}
const mcp_json_t* mcp_client_server_capabilities(const mcp_client_t* c) {
    assert(c);
    return c->server_capabilities;
}

int mcp_client_last_rpc_code(const mcp_client_t* c) {
    assert(c);
    return c->last_rpc_code;
}
const char* mcp_client_last_rpc_message(const mcp_client_t* c) {
    assert(c);
    return c->last_rpc_message ? c->last_rpc_message : "";
}

/* ------------------------------------------------------------------------- */
/* JSON-RPC plumbing                                                         */
/* ------------------------------------------------------------------------- */

static void set_rpc_error(mcp_client_t* c, int code, const char* msg) {
    free(c->last_rpc_message);
    c->last_rpc_code    = code;
    c->last_rpc_message = msg ? strdup(msg) : nullptr;
}

static void clear_rpc_error(mcp_client_t* c) {
    c->last_rpc_code = 0;
    free(c->last_rpc_message);
    c->last_rpc_message = nullptr;
}

static mcp_status_t send_notification(mcp_client_t* c,
                                      const char* method,
                                      mcp_json_t* params /* may be NULL, consumed */) {
    assert(c && method);
    mcp_json_t* msg = mcp_json_new_object();
    (void)mcp_json_object_set(msg, "jsonrpc", mcp_json_new_string("2.0"));
    (void)mcp_json_object_set(msg, "method",  mcp_json_new_string(method));
    if (params) (void)mcp_json_object_set(msg, "params", params);

    char* s = mcp_json_print(msg);
    mcp_json_free(msg);

    mcp_status_t rc = mcp_transport_send(c->transport, s, strlen(s));
    free(s);
    return rc;
}

/* Send a request and wait for a response with a matching id. Takes
 * ownership of params. On success *out_response is the complete JSON-RPC
 * response object (caller frees). Notifications / unrelated requests from
 * the server during the wait are discarded. */
static mcp_status_t rpc_call(mcp_client_t* c,
                             const char* method,
                             mcp_json_t* params,
                             mcp_json_t** out_response) {
    assert(c && method && out_response);
    *out_response = nullptr;

    int64_t id = c->next_id++;

    mcp_json_t* msg = mcp_json_new_object();
    (void)mcp_json_object_set(msg, "jsonrpc", mcp_json_new_string("2.0"));
    (void)mcp_json_object_set(msg, "id",      mcp_json_new_number((double)id));
    (void)mcp_json_object_set(msg, "method",  mcp_json_new_string(method));
    if (params) (void)mcp_json_object_set(msg, "params", params);

    char* s = mcp_json_print(msg);
    mcp_json_free(msg);

    mcp_status_t rc = mcp_transport_send(c->transport, s, strlen(s));
    free(s);
    if (rc != MCP_OK) return rc;

    /* Read messages until we find a response for our id. */
    for (;;) {
        char*  line = nullptr;
        size_t nlen = 0;
        rc = mcp_transport_recv(c->transport, &line, &nlen);
        if (rc != MCP_OK) return rc;

        char* err = nullptr;
        mcp_json_t* parsed = mcp_json_parse(line, nlen, &err);
        free(line);
        if (!parsed) {
            if (err) { fprintf(stderr, "mcp: parse: %s\n", err); free(err); }
            return MCP_ERR_PARSE;
        }
        if (mcp_json_type(parsed) != MCP_JSON_OBJECT) {
            mcp_json_free(parsed);
            return MCP_ERR_PROTOCOL;
        }

        const mcp_json_t* j_id = mcp_json_object_get(parsed, "id");
        if (!j_id || mcp_json_is_null(j_id)) {
            /* Notification or response to some other id — skip. */
            mcp_json_free(parsed);
            continue;
        }
        if (mcp_json_type(j_id) != MCP_JSON_NUMBER) {
            mcp_json_free(parsed);
            return MCP_ERR_PROTOCOL;
        }
        double got = mcp_json_as_number(j_id);
        if ((int64_t)got != id) {
            /* Not ours — discard and keep reading. */
            mcp_json_free(parsed);
            continue;
        }

        *out_response = parsed;
        return MCP_OK;
    }
}

/* Unwrap a JSON-RPC response object into result/error. */
static mcp_status_t unwrap_response(mcp_client_t* c,
                                    mcp_json_t* response,
                                    mcp_json_t** out_result) {
    assert(c && response);
    if (out_result) *out_result = nullptr;

    const mcp_json_t* err = mcp_json_object_get(response, "error");
    if (err) {
        if (mcp_json_type(err) != MCP_JSON_OBJECT) {
            mcp_json_free(response);
            return MCP_ERR_PROTOCOL;
        }
        const mcp_json_t* code_j = mcp_json_object_get(err, "code");
        const mcp_json_t* msg_j  = mcp_json_object_get(err, "message");
        int  code = (code_j && mcp_json_type(code_j) == MCP_JSON_NUMBER)
                    ? (int)mcp_json_as_number(code_j) : 0;
        size_t mlen = 0;
        const char* m = (msg_j && mcp_json_type(msg_j) == MCP_JSON_STRING)
                    ? mcp_json_as_string(msg_j, &mlen) : nullptr;
        set_rpc_error(c, code, m);
        mcp_json_free(response);
        return MCP_ERR_RPC;
    }

    const mcp_json_t* res = mcp_json_object_get(response, "result");
    if (!res) {
        mcp_json_free(response);
        return MCP_ERR_PROTOCOL;
    }
    if (out_result) {
        /* Detach `result` from the response by deep-copying. Simpler and
         * safe; responses are small in practice. */
        char* s = mcp_json_print(res);
        mcp_json_t* copy = mcp_json_parse(s, strlen(s), nullptr);
        free(s);
        if (!copy) { mcp_json_free(response); return MCP_ERR_NOMEM; }
        *out_result = copy;
    }
    mcp_json_free(response);
    clear_rpc_error(c);
    return MCP_OK;
}

/* ------------------------------------------------------------------------- */
/* initialize                                                                */
/* ------------------------------------------------------------------------- */

mcp_status_t mcp_client_initialize(mcp_client_t* c) {
    if (!c) return MCP_ERR_INVAL;
    if (c->initialized) return MCP_ERR_ALREADY_INIT;

    /* Build initialize params */
    mcp_json_t* params = mcp_json_new_object();
    (void)mcp_json_object_set(params, "protocolVersion", mcp_json_new_string(MCP_PROTOCOL_VERSION));

    mcp_json_t* caps = mcp_json_new_object();
    /* This client doesn't currently expose sampling/elicitation/roots. */
    (void)mcp_json_object_set(params, "capabilities", caps);

    mcp_json_t* info = mcp_json_new_object();
    (void)mcp_json_object_set(info, "name",    mcp_json_new_string(c->client_name));
    (void)mcp_json_object_set(info, "version", mcp_json_new_string(c->client_version));
    (void)mcp_json_object_set(params, "clientInfo", info);

    mcp_json_t*  response = nullptr;
    mcp_status_t rc = rpc_call(c, "initialize", params, &response);
    if (rc != MCP_OK) return rc;

    mcp_json_t* result = nullptr;
    rc = unwrap_response(c, response, &result);
    if (rc != MCP_OK) return rc;
    assert(result);

    if (mcp_json_type(result) != MCP_JSON_OBJECT) {
        mcp_json_free(result);
        return MCP_ERR_PROTOCOL;
    }

    const mcp_json_t* pv = mcp_json_object_get(result, "protocolVersion");
    if (!pv || mcp_json_type(pv) != MCP_JSON_STRING) {
        mcp_json_free(result);
        return MCP_ERR_PROTOCOL;
    }
    size_t pv_len = 0;
    const char* pv_s = mcp_json_as_string(pv, &pv_len);
    c->protocol_version = strndup(pv_s, pv_len);

    const mcp_json_t* si = mcp_json_object_get(result, "serverInfo");
    if (si && mcp_json_type(si) == MCP_JSON_OBJECT) {
        const mcp_json_t* nm = mcp_json_object_get(si, "name");
        const mcp_json_t* vr = mcp_json_object_get(si, "version");
        if (nm && mcp_json_type(nm) == MCP_JSON_STRING) {
            size_t n = 0; const char* s = mcp_json_as_string(nm, &n);
            c->server_name = strndup(s, n);
        }
        if (vr && mcp_json_type(vr) == MCP_JSON_STRING) {
            size_t n = 0; const char* s = mcp_json_as_string(vr, &n);
            c->server_version = strndup(s, n);
        }
    }

    const mcp_json_t* scaps = mcp_json_object_get(result, "capabilities");
    if (scaps) {
        /* Detach via print/parse round-trip. */
        char* s = mcp_json_print(scaps);
        c->server_capabilities = mcp_json_parse(s, strlen(s), nullptr);
        free(s);
    }

    mcp_json_free(result);

    /* Confirm we got a version we can speak. We only require that the
     * server returned some version; servers are expected to pick a
     * compatible version or error. */
    assert(c->protocol_version && *c->protocol_version);

    /* Tell the transport the negotiated protocol version so HTTP can set
     * the MCP-Protocol-Version header on subsequent requests. */
    mcp_transport_set_protocol_version(c->transport, c->protocol_version);

    /* Send notifications/initialized to complete the handshake. Only flip
     * `initialized` once the peer has seen it, so a failed notification
     * doesn't leave us half-initialized. */
    mcp_status_t nrc = send_notification(c, "notifications/initialized", nullptr);
    if (nrc != MCP_OK) return nrc;

    c->initialized = true;
    return MCP_OK;
}

/* ------------------------------------------------------------------------- */
/* Public request API                                                        */
/* ------------------------------------------------------------------------- */

mcp_status_t mcp_client_request(mcp_client_t* c,
                                const char* method,
                                mcp_json_t* params,
                                mcp_json_t** out_result) {
    if (!c || !method) { mcp_json_free(params); return MCP_ERR_INVAL; }
    mcp_json_t*  response = nullptr;
    mcp_status_t rc = rpc_call(c, method, params, &response);
    if (rc != MCP_OK) return rc;
    return unwrap_response(c, response, out_result);
}

static mcp_status_t require_init(mcp_client_t* c) {
    if (!c) return MCP_ERR_INVAL;
    if (!c->initialized) return MCP_ERR_NOT_INITIALIZED;
    return MCP_OK;
}

mcp_status_t mcp_client_list_tools(mcp_client_t* c, mcp_json_t** out_result) {
    mcp_status_t rc = require_init(c);
    if (rc != MCP_OK) return rc;
    return mcp_client_request(c, "tools/list", nullptr, out_result);
}

mcp_status_t mcp_client_call_tool(mcp_client_t* c,
                                  const char* tool_name,
                                  mcp_json_t* arguments,
                                  mcp_json_t** out_result) {
    mcp_status_t rc = require_init(c);
    if (rc != MCP_OK) { mcp_json_free(arguments); return rc; }
    if (!tool_name)  { mcp_json_free(arguments); return MCP_ERR_INVAL; }

    mcp_json_t* params = mcp_json_new_object();
    (void)mcp_json_object_set(params, "name", mcp_json_new_string(tool_name));
    (void)mcp_json_object_set(params, "arguments",
                              arguments ? arguments : mcp_json_new_object());
    return mcp_client_request(c, "tools/call", params, out_result);
}

mcp_status_t mcp_client_list_resources(mcp_client_t* c, mcp_json_t** out_result) {
    mcp_status_t rc = require_init(c);
    if (rc != MCP_OK) return rc;
    return mcp_client_request(c, "resources/list", nullptr, out_result);
}

mcp_status_t mcp_client_read_resource(mcp_client_t* c, const char* uri, mcp_json_t** out_result) {
    mcp_status_t rc = require_init(c);
    if (rc != MCP_OK) return rc;
    if (!uri) return MCP_ERR_INVAL;
    mcp_json_t* params = mcp_json_new_object();
    (void)mcp_json_object_set(params, "uri", mcp_json_new_string(uri));
    return mcp_client_request(c, "resources/read", params, out_result);
}

mcp_status_t mcp_client_list_prompts(mcp_client_t* c, mcp_json_t** out_result) {
    mcp_status_t rc = require_init(c);
    if (rc != MCP_OK) return rc;
    return mcp_client_request(c, "prompts/list", nullptr, out_result);
}

mcp_status_t mcp_client_get_prompt(mcp_client_t* c,
                                   const char* prompt_name,
                                   mcp_json_t* arguments,
                                   mcp_json_t** out_result) {
    mcp_status_t rc = require_init(c);
    if (rc != MCP_OK) { mcp_json_free(arguments); return rc; }
    if (!prompt_name) { mcp_json_free(arguments); return MCP_ERR_INVAL; }
    mcp_json_t* params = mcp_json_new_object();
    (void)mcp_json_object_set(params, "name", mcp_json_new_string(prompt_name));
    if (arguments) (void)mcp_json_object_set(params, "arguments", arguments);
    return mcp_client_request(c, "prompts/get", params, out_result);
}

mcp_status_t mcp_client_ping(mcp_client_t* c) {
    mcp_status_t rc = require_init(c);
    if (rc != MCP_OK) return rc;
    mcp_json_t* result = nullptr;
    rc = mcp_client_request(c, "ping", nullptr, &result);
    mcp_json_free(result);
    return rc;
}
