/*
 * Tiny MCP server used by the client test suite.
 *
 * Reads newline-delimited JSON-RPC 2.0 from stdin, writes to stdout.
 * Implements the minimal surface needed to exercise the client:
 *   initialize          -> protocol handshake
 *   notifications/initialized (accepted, no-op)
 *   ping                -> {}
 *   tools/list          -> one "echo" tool
 *   tools/call (echo)   -> echoes arguments.message in a text content block
 *
 * Anything else gets a JSON-RPC "method not found" error.
 */
#include "mcp/mcp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* Line-buffered stdin reader. Returns 0 on EOF. */
static char* read_line(size_t* out_len) {
    size_t cap  = 256, len = 0;
    char*  buf  = (char*)malloc(cap);
    if (!buf) return nullptr;
    for (;;) {
        int c = fgetc(stdin);
        if (c == EOF) { if (len == 0) { free(buf); return nullptr; } break; }
        if (c == '\n') break;
        if (len + 2 > cap) { cap *= 2; buf = (char*)realloc(buf, cap); }
        buf[len++] = (char)c;
    }
    buf[len]  = '\0';
    *out_len  = len;
    return buf;
}

static void write_json(const mcp_json_t* j) {
    char* s = mcp_json_print(j);
    fputs(s, stdout);
    fputc('\n', stdout);
    fflush(stdout);
    free(s);
}

static mcp_json_t* make_error(const mcp_json_t* id, int code, const char* msg) {
    mcp_json_t* resp = mcp_json_new_object();
    mcp_json_object_set(resp, "jsonrpc", mcp_json_new_string("2.0"));
    if (id) {
        char* s = mcp_json_print(id);
        mcp_json_object_set(resp, "id", mcp_json_parse(s, strlen(s), nullptr));
        free(s);
    } else {
        mcp_json_object_set(resp, "id", mcp_json_new_null());
    }
    mcp_json_t* e = mcp_json_new_object();
    mcp_json_object_set(e, "code",    mcp_json_new_number((double)code));
    mcp_json_object_set(e, "message", mcp_json_new_string(msg));
    mcp_json_object_set(resp, "error", e);
    return resp;
}

static mcp_json_t* make_result(const mcp_json_t* id, mcp_json_t* result) {
    mcp_json_t* resp = mcp_json_new_object();
    mcp_json_object_set(resp, "jsonrpc", mcp_json_new_string("2.0"));
    char* s = mcp_json_print(id);
    mcp_json_object_set(resp, "id", mcp_json_parse(s, strlen(s), nullptr));
    free(s);
    mcp_json_object_set(resp, "result", result);
    return resp;
}

static mcp_json_t* handle_initialize(void) {
    mcp_json_t* r = mcp_json_new_object();
    mcp_json_object_set(r, "protocolVersion", mcp_json_new_string(MCP_PROTOCOL_VERSION));
    mcp_json_t* caps = mcp_json_new_object();
    mcp_json_object_set(caps, "tools", mcp_json_new_object());
    mcp_json_object_set(r, "capabilities", caps);
    mcp_json_t* si = mcp_json_new_object();
    mcp_json_object_set(si, "name",    mcp_json_new_string("mock-server"));
    mcp_json_object_set(si, "version", mcp_json_new_string("0.0.1"));
    mcp_json_object_set(r, "serverInfo", si);
    return r;
}

static mcp_json_t* handle_tools_list(void) {
    mcp_json_t* r     = mcp_json_new_object();
    mcp_json_t* tools = mcp_json_new_array();

    mcp_json_t* t = mcp_json_new_object();
    mcp_json_object_set(t, "name",        mcp_json_new_string("echo"));
    mcp_json_object_set(t, "description", mcp_json_new_string("Echoes a message back"));

    mcp_json_t* schema = mcp_json_new_object();
    mcp_json_object_set(schema, "type", mcp_json_new_string("object"));
    mcp_json_t* props = mcp_json_new_object();
    mcp_json_t* msg   = mcp_json_new_object();
    mcp_json_object_set(msg, "type", mcp_json_new_string("string"));
    mcp_json_object_set(props, "message", msg);
    mcp_json_object_set(schema, "properties", props);
    mcp_json_t* required = mcp_json_new_array();
    mcp_json_array_append(required, mcp_json_new_string("message"));
    mcp_json_object_set(schema, "required", required);
    mcp_json_object_set(t, "inputSchema", schema);

    mcp_json_array_append(tools, t);
    mcp_json_object_set(r, "tools", tools);
    return r;
}

static mcp_json_t* handle_tools_call(const mcp_json_t* params) {
    const mcp_json_t* name = params ? mcp_json_object_get(params, "name") : nullptr;
    if (!name || mcp_json_type(name) != MCP_JSON_STRING) return nullptr;
    size_t nlen = 0;
    const char* nm = mcp_json_as_string(name, &nlen);
    if (strncmp(nm, "echo", nlen) != 0) return nullptr;

    const mcp_json_t* args = mcp_json_object_get(params, "arguments");
    const mcp_json_t* m    = args ? mcp_json_object_get(args, "message") : nullptr;
    size_t      mlen = 0;
    const char* text = (m && mcp_json_type(m) == MCP_JSON_STRING)
                       ? mcp_json_as_string(m, &mlen) : "";

    mcp_json_t* r       = mcp_json_new_object();
    mcp_json_t* content = mcp_json_new_array();
    mcp_json_t* block   = mcp_json_new_object();
    mcp_json_object_set(block, "type", mcp_json_new_string("text"));
    mcp_json_object_set(block, "text", mcp_json_new_string_len(text, mlen));
    mcp_json_array_append(content, block);
    mcp_json_object_set(r, "content", content);
    return r;
}

int main(void) {
    setvbuf(stdout, nullptr, _IOLBF, 0);
    for (;;) {
        size_t len  = 0;
        char*  line = read_line(&len);
        if (!line) break;

        char* err = nullptr;
        mcp_json_t* msg = mcp_json_parse(line, len, &err);
        free(line);
        if (!msg) {
            mcp_json_t* e = make_error(nullptr, -32700, err ? err : "parse error");
            free(err);
            write_json(e);
            mcp_json_free(e);
            continue;
        }

        const mcp_json_t* method_j = mcp_json_object_get(msg, "method");
        const mcp_json_t* id       = mcp_json_object_get(msg, "id");
        const mcp_json_t* params   = mcp_json_object_get(msg, "params");

        if (!method_j || mcp_json_type(method_j) != MCP_JSON_STRING) {
            mcp_json_t* e = make_error(id, -32600, "invalid request");
            write_json(e);
            mcp_json_free(e);
            mcp_json_free(msg);
            continue;
        }
        size_t      mlen   = 0;
        const char* method = mcp_json_as_string(method_j, &mlen);

        /* Notifications have no id. Just ack by ignoring. */
        if (!id || mcp_json_is_null(id)) {
            mcp_json_free(msg);
            continue;
        }

        mcp_json_t* result = nullptr;
        if      (strncmp(method, "initialize", mlen) == 0 && mlen == 10) result = handle_initialize();
        else if (strncmp(method, "ping", mlen) == 0      && mlen == 4)   result = mcp_json_new_object();
        else if (strncmp(method, "tools/list", mlen) == 0 && mlen == 10) result = handle_tools_list();
        else if (strncmp(method, "tools/call", mlen) == 0 && mlen == 10) result = handle_tools_call(params);

        if (result) {
            mcp_json_t* r = make_result(id, result);
            write_json(r);
            mcp_json_free(r);
        } else {
            mcp_json_t* e = make_error(id, -32601, "method not found");
            write_json(e);
            mcp_json_free(e);
        }
        mcp_json_free(msg);
    }
    return 0;
}
