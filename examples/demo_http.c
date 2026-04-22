/*
 * HTTP demo: connect to an MCP server over Streamable HTTP, run the
 * handshake, and either list tools or call one.
 *
 *   ./mcp_demo_http [url]                           -- list tools
 *   ./mcp_demo_http [url] --call NAME [k=v ...]     -- call a tool
 *
 * Default URL: http://localhost:8080/mcp
 */
#include "mcp/mcp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void die(const char* what, mcp_status_t rc, mcp_client_t* c) {
    fprintf(stderr, "error: %s: %s", what, mcp_status_str(rc));
    if (rc == MCP_ERR_RPC && c) {
        fprintf(stderr, " (code=%d, message=%s)",
                mcp_client_last_rpc_code(c),
                mcp_client_last_rpc_message(c));
    }
    fputc('\n', stderr);
    if (c) mcp_client_destroy(c);
    exit(1);
}

int main(int argc, char** argv) {
    const char* url = "http://localhost:8080/mcp";
    int  first_arg  = 1;
    if (argc >= 2 && strncmp(argv[1], "http", 4) == 0) {
        url = argv[1];
        first_arg = 2;
    }

    const char*  call_tool_name = nullptr;
    int          call_args_start = 0;
    if (first_arg < argc && strcmp(argv[first_arg], "--call") == 0) {
        if (first_arg + 1 >= argc) {
            fprintf(stderr, "--call requires a tool name\n");
            return 2;
        }
        call_tool_name  = argv[first_arg + 1];
        call_args_start = first_arg + 2;
    }

    mcp_client_config_t cfg = {
        .transport      = MCP_TRANSPORT_HTTP,
        .http           = { .url = url, .headers = nullptr },
        .client_name    = "c_mcp_demo_http",
        .client_version = "0.1.0",
    };

    mcp_client_t* c = mcp_client_create(&cfg);
    if (!c) { fprintf(stderr, "failed to open transport for %s\n", url); return 1; }

    mcp_status_t rc = mcp_client_initialize(c);
    if (rc != MCP_OK) die("initialize", rc, c);

    printf("connected to %s\n", url);
    printf("server: %s %s (protocol %s)\n",
           mcp_client_server_name(c)    ? mcp_client_server_name(c)    : "?",
           mcp_client_server_version(c) ? mcp_client_server_version(c) : "?",
           mcp_client_protocol_version(c));

    const mcp_json_t* caps = mcp_client_server_capabilities(c);
    if (caps) {
        char* s = mcp_json_print(caps);
        printf("capabilities: %s\n", s);
        free(s);
    }

    /* ping */
    rc = mcp_client_ping(c);
    printf("ping: %s\n", rc == MCP_OK ? "ok" : mcp_status_str(rc));

    if (call_tool_name) {
        /* Build arguments from key=value pairs. All values are strings. */
        mcp_json_t* args = mcp_json_new_object();
        for (int i = call_args_start; i < argc; ++i) {
            const char* eq = strchr(argv[i], '=');
            if (!eq) {
                fprintf(stderr, "bad arg '%s': expected key=value\n", argv[i]);
                mcp_json_free(args);
                mcp_client_destroy(c);
                return 2;
            }
            char* key = strndup(argv[i], (size_t)(eq - argv[i]));
            mcp_json_object_set(args, key, mcp_json_new_string(eq + 1));
            free(key);
        }

        mcp_json_t* res = nullptr;
        rc = mcp_client_call_tool(c, call_tool_name, args, &res);
        if (rc != MCP_OK) {
            if (rc == MCP_ERR_RPC)
                fprintf(stderr, "tools/call %s: %s\n",
                        call_tool_name, mcp_client_last_rpc_message(c));
            else
                fprintf(stderr, "tools/call %s: %s\n",
                        call_tool_name, mcp_status_str(rc));
            mcp_client_destroy(c);
            return 1;
        }
        char* s = mcp_json_print(res);
        printf("result: %s\n", s);
        free(s);
        mcp_json_free(res);
    } else {
        /* tools/list */
        mcp_json_t* tlist = nullptr;
        rc = mcp_client_list_tools(c, &tlist);
        if (rc != MCP_OK) {
            if (rc == MCP_ERR_RPC)
                fprintf(stderr, "tools/list: %s\n", mcp_client_last_rpc_message(c));
            else
                fprintf(stderr, "tools/list: %s\n", mcp_status_str(rc));
        } else {
            const mcp_json_t* tools = mcp_json_object_get(tlist, "tools");
            size_t n = tools ? mcp_json_array_size(tools) : 0;
            printf("%zu tool%s:\n", n, n == 1 ? "" : "s");
            for (size_t i = 0; i < n; ++i) {
                const mcp_json_t* t    = mcp_json_array_get(tools, i);
                const mcp_json_t* name = mcp_json_object_get(t, "name");
                const mcp_json_t* desc = mcp_json_object_get(t, "description");
                size_t nlen = 0, dlen = 0;
                const char* ns = name ? mcp_json_as_string(name, &nlen) : "?";
                const char* ds = desc ? mcp_json_as_string(desc, &dlen) : "";
                printf("  - %.*s : %.*s\n",
                       (int)nlen, ns, (int)dlen, ds);
            }
            mcp_json_free(tlist);
        }
    }

    mcp_client_destroy(c);
    return 0;
}
