/* Internal JSON representation. Public callers should include <mcp/mcp.h>. */
#ifndef MCP_JSON_INTERNAL_H
#define MCP_JSON_INTERNAL_H

#include "mcp/mcp.h"

/* Concrete layout of mcp_json_t. The public header only forward-declares. */
struct mcp_json_object_entry {
    char*        key;      /* owned, NUL-terminated */
    size_t       key_len;  /* byte length excluding NUL */
    mcp_json_t*  value;    /* owned */
};

struct mcp_json {
    mcp_json_type_t type;
    union {
        bool   b;
        double n;
        struct {
            char*  data;   /* owned, NUL-terminated */
            size_t len;    /* byte length excluding NUL */
        } s;
        struct {
            mcp_json_t** items;
            size_t       len;
            size_t       cap;
        } arr;
        struct {
            struct mcp_json_object_entry* items;
            size_t                        len;
            size_t                        cap;
        } obj;
    } u;
};

#endif
