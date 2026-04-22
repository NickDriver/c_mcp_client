/*
 * End-to-end test: spawn mock_server and drive the client through the
 * MCP handshake, tools discovery, and tools/call.
 *
 * The mock_server binary path is supplied at compile time via
 * MCP_MOCK_SERVER_PATH (set in CMakeLists).
 */
#include "mcp/mcp.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef MCP_MOCK_SERVER_PATH
#  error "MCP_MOCK_SERVER_PATH must be defined"
#endif

#define CHECK(cond) do {                                           \
    if (!(cond)) {                                                 \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1;                                                  \
    }                                                              \
} while (0)

static void on_log(void* ud, const char* line, size_t len) {
    (void)ud;
    fprintf(stderr, "[server] %.*s\n", (int)len, line);
}

int main(void) {
    const char* argv[] = { MCP_MOCK_SERVER_PATH, nullptr };
    mcp_client_config_t cfg = {
        .transport        = MCP_TRANSPORT_STDIO,
        .stdio            = { .argv = argv, .env = nullptr },
        .client_name      = "mcp-test",
        .client_version   = "0.0.1",
        .on_server_log    = on_log,
        .on_server_log_ud = nullptr,
    };

    mcp_client_t* c = mcp_client_create(&cfg);
    CHECK(c);

    mcp_status_t rc = mcp_client_initialize(c);
    if (rc != MCP_OK) {
        fprintf(stderr, "initialize failed: %s\n", mcp_status_str(rc));
        return 1;
    }
    CHECK(strcmp(mcp_client_protocol_version(c), MCP_PROTOCOL_VERSION) == 0);
    CHECK(mcp_client_server_name(c)    && strcmp(mcp_client_server_name(c),    "mock-server") == 0);
    CHECK(mcp_client_server_version(c) && strcmp(mcp_client_server_version(c), "0.0.1")       == 0);
    CHECK(mcp_client_server_capabilities(c));

    rc = mcp_client_ping(c);
    CHECK(rc == MCP_OK);

    /* tools/list */
    mcp_json_t* tlist = nullptr;
    rc = mcp_client_list_tools(c, &tlist);
    CHECK(rc == MCP_OK);
    CHECK(tlist);
    const mcp_json_t* tools = mcp_json_object_get(tlist, "tools");
    CHECK(tools && mcp_json_type(tools) == MCP_JSON_ARRAY);
    CHECK(mcp_json_array_size(tools) == 1);
    const mcp_json_t* first = mcp_json_array_get(tools, 0);
    const mcp_json_t* name  = mcp_json_object_get(first, "name");
    size_t nlen = 0;
    const char* ns = mcp_json_as_string(name, &nlen);
    CHECK(ns && strncmp(ns, "echo", nlen) == 0);
    mcp_json_free(tlist);

    /* tools/call echo */
    mcp_json_t* args = mcp_json_new_object();
    mcp_json_object_set(args, "message", mcp_json_new_string("hello mcp"));
    mcp_json_t* result = nullptr;
    rc = mcp_client_call_tool(c, "echo", args, &result);
    CHECK(rc == MCP_OK);
    CHECK(result);
    const mcp_json_t* content = mcp_json_object_get(result, "content");
    CHECK(content && mcp_json_type(content) == MCP_JSON_ARRAY);
    const mcp_json_t* block = mcp_json_array_get(content, 0);
    const mcp_json_t* text  = mcp_json_object_get(block, "text");
    size_t tlen = 0;
    const char* ts = mcp_json_as_string(text, &tlen);
    CHECK(ts && strncmp(ts, "hello mcp", tlen) == 0);
    mcp_json_free(result);

    /* method not found -> MCP_ERR_RPC with code -32601 */
    mcp_json_t* dummy = nullptr;
    rc = mcp_client_request(c, "does/not/exist", nullptr, &dummy);
    CHECK(rc == MCP_ERR_RPC);
    CHECK(mcp_client_last_rpc_code(c) == -32601);
    CHECK(dummy == nullptr);

    mcp_client_destroy(c);
    puts("client: OK");
    return 0;
}
