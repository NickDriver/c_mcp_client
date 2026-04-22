/*
 * Demo: spawn an MCP server and print its tools / capabilities.
 *
 *   ./mcp_demo <server-cmd> [args...]
 *
 * Example:
 *   ./mcp_demo uvx mcp-server-fetch
 *   ./mcp_demo npx -y @modelcontextprotocol/server-everything
 *   ./mcp_demo ./mcp_test_mock_server
 */
#include "mcp/mcp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void on_log(void* ud, const char* line, size_t len) {
    (void)ud;
    fprintf(stderr, "[server] %.*s\n", (int)len, line);
}

static void die(const char* what, mcp_status_t rc, mcp_client_t* c) {
    fprintf(stderr, "error: %s: %s", what, mcp_status_str(rc));
    if (rc == MCP_ERR_RPC && c) {
        const char* msg = mcp_client_last_rpc_message(c);
        fprintf(stderr, " (code=%d, message=%s)",
                mcp_client_last_rpc_code(c),
                msg ? msg : "(none)");
    }
    fputc('\n', stderr);
    if (c) mcp_client_destroy(c);
    exit(1);
}

int main(int argc, char** argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s <server-cmd> [args...]\n", argv[0]);
        return 2;
    }

    /* Build NULL-terminated argv pointing at argv[1..] */
    const char** child_argv = (const char**)calloc((size_t)argc, sizeof *child_argv);
    for (int i = 1; i < argc; ++i) child_argv[i - 1] = argv[i];
    child_argv[argc - 1] = nullptr;

    mcp_client_config_t cfg = {
        .transport        = MCP_TRANSPORT_STDIO,
        .stdio            = { .argv = child_argv, .env = nullptr },
        .client_name      = "c_mcp_demo",
        .client_version   = "0.1.0",
        .on_server_log    = on_log,
        .on_server_log_ud = nullptr,
    };

    mcp_client_t* c  = mcp_client_create(&cfg);
    if (!c) { fprintf(stderr, "failed to spawn server\n"); free(child_argv); return 1; }

    mcp_status_t rc = mcp_client_initialize(c);
    if (rc != MCP_OK) { free(child_argv); die("initialize", rc, c); }

    printf("connected: %s %s (protocol %s)\n",
           mcp_client_server_name(c)    ? mcp_client_server_name(c)    : "?",
           mcp_client_server_version(c) ? mcp_client_server_version(c) : "?",
           mcp_client_protocol_version(c));

    const mcp_json_t* caps = mcp_client_server_capabilities(c);
    if (caps) {
        char* s = mcp_json_print(caps);
        printf("capabilities: %s\n", s);
        free(s);
    }

    /* tools/list */
    mcp_json_t* tlist = nullptr;
    rc = mcp_client_list_tools(c, &tlist);
    if (rc == MCP_OK) {
        const mcp_json_t* tools = mcp_json_object_get(tlist, "tools");
        size_t n = tools ? mcp_json_array_size(tools) : 0;
        printf("%zu tool%s:\n", n, n == 1 ? "" : "s");
        for (size_t i = 0; i < n; ++i) {
            const mcp_json_t* t    = mcp_json_array_get(tools, i);
            const mcp_json_t* name = mcp_json_object_get(t, "name");
            const mcp_json_t* desc = mcp_json_object_get(t, "description");
            size_t nlen = 0, dlen = 0;
            const char* ns = name ? mcp_json_as_string(name, &nlen) : nullptr;
            const char* ds = desc ? mcp_json_as_string(desc, &dlen) : nullptr;
            if (!ns) { ns = "?"; nlen = 1; }
            if (!ds) { ds = "";  dlen = 0; }
            printf("  - %.*s : %.*s\n",
                   (int)nlen, ns, (int)dlen, ds);
        }
        mcp_json_free(tlist);
    } else if (rc == MCP_ERR_RPC) {
        const char* msg = mcp_client_last_rpc_message(c);
        fprintf(stderr, "tools/list: %s\n", msg ? msg : "(no message)");
    } else {
        fprintf(stderr, "tools/list: %s\n", mcp_status_str(rc));
    }

    mcp_client_destroy(c);
    free(child_argv);
    return 0;
}
