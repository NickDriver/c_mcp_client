#include "mcp/mcp.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do {                                           \
    if (!(cond)) {                                                 \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        return 1;                                                  \
    }                                                              \
} while (0)

static int test_roundtrip(const char* in, const char* expected) {
    char*       err = nullptr;
    mcp_json_t* j   = mcp_json_parse(in, strlen(in), &err);
    if (!j) { fprintf(stderr, "parse failed: %s\n", err ? err : "?"); free(err); return 1; }
    char* out = mcp_json_print(j);
    if (strcmp(out, expected) != 0) {
        fprintf(stderr, "mismatch: got '%s' want '%s'\n", out, expected);
        free(out); mcp_json_free(j); return 1;
    }
    free(out);
    mcp_json_free(j);
    return 0;
}

int main(void) {
    /* primitives */
    CHECK(test_roundtrip("null",       "null") == 0);
    CHECK(test_roundtrip("true",       "true") == 0);
    CHECK(test_roundtrip("false",      "false") == 0);
    CHECK(test_roundtrip("42",         "42") == 0);
    CHECK(test_roundtrip("-3.5",       "-3.5") == 0);
    CHECK(test_roundtrip("\"hello\"",  "\"hello\"") == 0);

    /* escapes */
    CHECK(test_roundtrip("\"a\\nb\"",  "\"a\\nb\"") == 0);
    CHECK(test_roundtrip("\"\\u0041\"", "\"A\"") == 0);

    /* composite */
    CHECK(test_roundtrip("[]",                 "[]") == 0);
    CHECK(test_roundtrip("{}",                 "{}") == 0);
    CHECK(test_roundtrip("[1,2,3]",            "[1,2,3]") == 0);
    CHECK(test_roundtrip("{\"a\":1,\"b\":[true,null]}",
                         "{\"a\":1,\"b\":[true,null]}") == 0);

    /* whitespace tolerance */
    CHECK(test_roundtrip("  [ 1 , 2 , 3 ] ", "[1,2,3]") == 0);

    /* object accessors */
    mcp_json_t* o = mcp_json_new_object();
    mcp_json_object_set(o, "x", mcp_json_new_number(7));
    mcp_json_object_set(o, "y", mcp_json_new_string("hi"));
    CHECK(mcp_json_object_size(o) == 2);
    const mcp_json_t* xv = mcp_json_object_get(o, "x");
    CHECK(xv && mcp_json_type(xv) == MCP_JSON_NUMBER);
    CHECK(mcp_json_as_number(xv) == 7.0);

    /* overwrite */
    mcp_json_object_set(o, "x", mcp_json_new_number(9));
    CHECK(mcp_json_object_size(o) == 2);
    CHECK(mcp_json_as_number(mcp_json_object_get(o, "x")) == 9.0);
    mcp_json_free(o);

    /* arrays */
    mcp_json_t* a = mcp_json_new_array();
    mcp_json_array_append(a, mcp_json_new_number(1));
    mcp_json_array_append(a, mcp_json_new_number(2));
    CHECK(mcp_json_array_size(a) == 2);
    CHECK(mcp_json_as_number(mcp_json_array_get(a, 1)) == 2.0);
    mcp_json_free(a);

    /* parse error surfaces */
    char* err = nullptr;
    mcp_json_t* bad = mcp_json_parse("{", 1, &err);
    CHECK(bad == nullptr);
    CHECK(err != nullptr);
    free(err);

    /* UTF-8 pass-through */
    const char* utf8 = "\"caf\xc3\xa9\"";
    char* err2 = nullptr;
    mcp_json_t* s = mcp_json_parse(utf8, strlen(utf8), &err2);
    CHECK(s);
    size_t n = 0;
    CHECK(strcmp(mcp_json_as_string(s, &n), "caf\xc3\xa9") == 0);
    CHECK(n == 5);
    mcp_json_free(s);

    /* Surrogate pair -> 4-byte UTF-8 */
    const char* pair = "\"\\uD83D\\uDE00\"";  /* U+1F600 */
    mcp_json_t* sp   = mcp_json_parse(pair, strlen(pair), nullptr);
    CHECK(sp);
    size_t spn = 0;
    const char* spv = mcp_json_as_string(sp, &spn);
    CHECK(spn == 4);
    CHECK((unsigned char)spv[0] == 0xF0 && (unsigned char)spv[1] == 0x9F &&
          (unsigned char)spv[2] == 0x98 && (unsigned char)spv[3] == 0x80);
    mcp_json_free(sp);

    puts("json: OK");
    return 0;
}
