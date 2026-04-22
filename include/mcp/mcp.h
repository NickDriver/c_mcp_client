/*
 * MCP (Model Context Protocol) client SDK — public API.
 *
 * C23. JSON-RPC 2.0 over:
 *   - stdio (subprocess)
 *   - Streamable HTTP (http://) and HTTPS (https://, requires TLS build)
 *
 * Protocol version: 2025-06-18.
 * https://modelcontextprotocol.io/specification/2025-06-18
 */
#ifndef MCP_H
#define MCP_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MCP_PROTOCOL_VERSION "2025-06-18"

/* ------------------------------------------------------------------------- */
/* Error codes                                                               */
/* ------------------------------------------------------------------------- */

typedef enum : int {
    MCP_OK                    =  0,
    MCP_ERR_INVAL             = -1,   /* bad argument */
    MCP_ERR_NOMEM             = -2,   /* allocation failed */
    MCP_ERR_IO                = -3,   /* read/write/spawn failure */
    MCP_ERR_PARSE             = -4,   /* malformed JSON */
    MCP_ERR_PROTOCOL          = -5,   /* JSON-RPC framing / shape violation */
    MCP_ERR_RPC               = -6,   /* server returned a JSON-RPC error */
    MCP_ERR_CLOSED            = -7,   /* transport closed by peer */
    MCP_ERR_NOT_INITIALIZED   = -8,   /* op requires mcp_client_initialize() */
    MCP_ERR_ALREADY_INIT      = -9,
    MCP_ERR_INCOMPAT_VERSION  = -10,
} mcp_status_t;

const char* mcp_status_str(mcp_status_t s);

/* ------------------------------------------------------------------------- */
/* JSON value (opaque, reference-counted for owned subtrees).                */
/* ------------------------------------------------------------------------- */

typedef enum : int {
    MCP_JSON_NULL   = 0,
    MCP_JSON_BOOL   = 1,
    MCP_JSON_NUMBER = 2,
    MCP_JSON_STRING = 3,
    MCP_JSON_ARRAY  = 4,
    MCP_JSON_OBJECT = 5,
} mcp_json_type_t;

typedef struct mcp_json mcp_json_t;

[[nodiscard]] mcp_json_t* mcp_json_new_null(void);
[[nodiscard]] mcp_json_t* mcp_json_new_bool(bool v);
[[nodiscard]] mcp_json_t* mcp_json_new_number(double v);
[[nodiscard]] mcp_json_t* mcp_json_new_string(const char* s);
[[nodiscard]] mcp_json_t* mcp_json_new_string_len(const char* s, size_t len);
[[nodiscard]] mcp_json_t* mcp_json_new_array(void);
[[nodiscard]] mcp_json_t* mcp_json_new_object(void);

/* Free a JSON tree. Safe on NULL. */
void mcp_json_free(mcp_json_t* j);

mcp_json_type_t mcp_json_type(const mcp_json_t* j);
bool            mcp_json_is_null  (const mcp_json_t* j);

bool            mcp_json_as_bool  (const mcp_json_t* j);
double          mcp_json_as_number(const mcp_json_t* j);
/* Returns NUL-terminated UTF-8. If out_len != NULL, filled with byte length
 * (excluding the terminator). Returns NULL when j is not a string. */
const char*     mcp_json_as_string(const mcp_json_t* j, size_t* out_len);

/* Array ops. Append takes ownership of `v`. */
size_t             mcp_json_array_size (const mcp_json_t* j);
const mcp_json_t*  mcp_json_array_get  (const mcp_json_t* j, size_t i);
mcp_status_t       mcp_json_array_append(mcp_json_t* arr, mcp_json_t* v);

/* Object ops. `set` takes ownership of `v`. If `key` already exists, the
 * previous value is freed and replaced. */
size_t             mcp_json_object_size     (const mcp_json_t* j);
const char*        mcp_json_object_key_at   (const mcp_json_t* j, size_t i);
const mcp_json_t*  mcp_json_object_value_at (const mcp_json_t* j, size_t i);
const mcp_json_t*  mcp_json_object_get      (const mcp_json_t* j, const char* key);
mcp_status_t       mcp_json_object_set      (mcp_json_t* obj, const char* key, mcp_json_t* v);

/* Parse UTF-8 JSON. Sets *err to a malloc()ed message on failure (caller frees). */
[[nodiscard]] mcp_json_t* mcp_json_parse(const char* src, size_t len, char** err);

/* Serialize to a malloc()ed NUL-terminated string. Caller frees. */
[[nodiscard]] char* mcp_json_print(const mcp_json_t* j);

/* ------------------------------------------------------------------------- */
/* Client                                                                    */
/* ------------------------------------------------------------------------- */

typedef struct mcp_client mcp_client_t;

typedef enum : int {
    MCP_TRANSPORT_STDIO = 0,
    MCP_TRANSPORT_HTTP  = 1,
} mcp_transport_kind_t;

typedef struct {
    mcp_transport_kind_t transport;

    /* STDIO transport (transport == MCP_TRANSPORT_STDIO) */
    struct {
        /* Subprocess to spawn. argv must be NULL-terminated. argv[0] is the
         * executable (PATH is searched via execvp). */
        const char* const* argv;
        /* Optional environment additions (NAME=VALUE strings, NULL-terminated).
         * May be NULL to inherit the parent's environment only. */
        const char* const* env;
    } stdio;

    /* HTTP Streamable transport (transport == MCP_TRANSPORT_HTTP) */
    struct {
        /* Endpoint URL, e.g. "http://localhost:8080/mcp" or
         * "https://example.com/mcp". HTTPS requires the library to have
         * been built with MCP_WITH_TLS; otherwise mcp_client_create()
         * returns NULL. */
        const char* url;
        /* Optional literal header lines (NULL-terminated). Example:
         *   {"Authorization: Bearer abc", NULL}. */
        const char* const* headers;
    } http;

    /* Identity advertised to the server. Required. */
    const char* client_name;
    const char* client_version;

    /* STDIO only: receive stderr lines from the server (line-buffered).
     * May be NULL. The callback must not retain the pointer past its call. */
    void (*on_server_log)(void* ud, const char* line, size_t len);
    void* on_server_log_ud;
} mcp_client_config_t;

[[nodiscard]] mcp_client_t* mcp_client_create(const mcp_client_config_t* cfg);
void                        mcp_client_destroy(mcp_client_t* c);

/* Perform the initialize / notifications/initialized handshake. */
mcp_status_t mcp_client_initialize(mcp_client_t* c);

/* Negotiated protocol version string (NUL-terminated). Valid after
 * initialize(). Never NULL on a live client. */
const char* mcp_client_protocol_version(const mcp_client_t* c);

/* Server identity. Valid after initialize(). May return NULL if server
 * omitted the field. */
const char* mcp_client_server_name   (const mcp_client_t* c);
const char* mcp_client_server_version(const mcp_client_t* c);

/* The server's advertised capabilities as a JSON object (borrowed, valid
 * until destroy). NULL before initialize(). */
const mcp_json_t* mcp_client_server_capabilities(const mcp_client_t* c);

/* Most recent JSON-RPC error details, if the last call returned MCP_ERR_RPC.
 * Valid until the next request call on the same client. */
int          mcp_client_last_rpc_code   (const mcp_client_t* c);
const char*  mcp_client_last_rpc_message(const mcp_client_t* c);

/*
 * Generic typed request. Sends {"jsonrpc":"2.0","id":N,"method":method,
 * "params":params} and waits for the matching response.
 *
 * `params` may be NULL. Ownership transfers to the library (freed before
 * return). On success, *out_result is set to a newly-allocated JSON value
 * (the contents of `result`); caller frees with mcp_json_free().
 */
mcp_status_t mcp_client_request(mcp_client_t* c,
                                const char* method,
                                mcp_json_t* params,
                                mcp_json_t** out_result);

/* Convenience wrappers. All require mcp_client_initialize() first. */

/* tools/list -> result object (contains "tools" array). */
mcp_status_t mcp_client_list_tools(mcp_client_t* c, mcp_json_t** out_result);

/* tools/call. `arguments` may be NULL. Library takes ownership. */
mcp_status_t mcp_client_call_tool(mcp_client_t* c,
                                  const char* tool_name,
                                  mcp_json_t* arguments,
                                  mcp_json_t** out_result);

/* resources/list */
mcp_status_t mcp_client_list_resources(mcp_client_t* c, mcp_json_t** out_result);

/* resources/read */
mcp_status_t mcp_client_read_resource(mcp_client_t* c,
                                      const char* uri,
                                      mcp_json_t** out_result);

/* prompts/list */
mcp_status_t mcp_client_list_prompts(mcp_client_t* c, mcp_json_t** out_result);

/* prompts/get */
mcp_status_t mcp_client_get_prompt(mcp_client_t* c,
                                   const char* prompt_name,
                                   mcp_json_t* arguments,
                                   mcp_json_t** out_result);

/* ping */
mcp_status_t mcp_client_ping(mcp_client_t* c);

#ifdef __cplusplus
}
#endif

#endif /* MCP_H */
