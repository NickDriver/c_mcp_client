/*
 * Minimal JSON parser / serializer for the MCP client SDK.
 *
 * Goals:
 *   - correct on well-formed JSON (RFC 8259) to the extent MCP needs
 *   - no external dependencies
 *   - clear errors, assertions on programmer-visible invariants
 *
 * Non-goals:
 *   - full IEEE-754 round-trip of all doubles
 *   - streaming / incremental parse
 */
#include "mcp_json.h"

#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ========================================================================= */
/* Small helpers                                                             */
/* ========================================================================= */

static void* xmalloc(size_t n) {
    void* p = malloc(n ? n : 1);
    assert(p && "out of memory");
    return p;
}

static void* xrealloc(void* p, size_t n) {
    void* q = realloc(p, n ? n : 1);
    assert(q && "out of memory");
    return q;
}

static char* xstrndup(const char* s, size_t n) {
    char* p = (char*)xmalloc(n + 1);
    if (n) memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

/* ========================================================================= */
/* Constructors / destructor                                                 */
/* ========================================================================= */

static mcp_json_t* alloc_node(mcp_json_type_t t) {
    mcp_json_t* j = (mcp_json_t*)xmalloc(sizeof *j);
    memset(j, 0, sizeof *j);
    j->type = t;
    return j;
}

mcp_json_t* mcp_json_new_null(void)           { return alloc_node(MCP_JSON_NULL); }
mcp_json_t* mcp_json_new_bool(bool v)         { mcp_json_t* j = alloc_node(MCP_JSON_BOOL);   j->u.b = v; return j; }
mcp_json_t* mcp_json_new_number(double v)     { mcp_json_t* j = alloc_node(MCP_JSON_NUMBER); j->u.n = v; return j; }
mcp_json_t* mcp_json_new_array(void)          { return alloc_node(MCP_JSON_ARRAY); }
mcp_json_t* mcp_json_new_object(void)         { return alloc_node(MCP_JSON_OBJECT); }

mcp_json_t* mcp_json_new_string_len(const char* s, size_t len) {
    assert(s != nullptr || len == 0);
    mcp_json_t* j = alloc_node(MCP_JSON_STRING);
    j->u.s.data = xstrndup(s ? s : "", len);
    j->u.s.len  = len;
    return j;
}

mcp_json_t* mcp_json_new_string(const char* s) {
    assert(s != nullptr);
    return mcp_json_new_string_len(s, strlen(s));
}

void mcp_json_free(mcp_json_t* j) {
    if (!j) return;
    switch (j->type) {
    case MCP_JSON_NULL:
    case MCP_JSON_BOOL:
    case MCP_JSON_NUMBER:
        break;
    case MCP_JSON_STRING:
        free(j->u.s.data);
        break;
    case MCP_JSON_ARRAY:
        for (size_t i = 0; i < j->u.arr.len; ++i) mcp_json_free(j->u.arr.items[i]);
        free(j->u.arr.items);
        break;
    case MCP_JSON_OBJECT:
        for (size_t i = 0; i < j->u.obj.len; ++i) {
            free(j->u.obj.items[i].key);
            mcp_json_free(j->u.obj.items[i].value);
        }
        free(j->u.obj.items);
        break;
    }
    free(j);
}

/* ========================================================================= */
/* Accessors                                                                 */
/* ========================================================================= */

mcp_json_type_t mcp_json_type(const mcp_json_t* j) {
    assert(j);
    return j->type;
}

bool mcp_json_is_null(const mcp_json_t* j) {
    return j == nullptr || j->type == MCP_JSON_NULL;
}

bool mcp_json_as_bool(const mcp_json_t* j) {
    assert(j && j->type == MCP_JSON_BOOL);
    return j->u.b;
}

double mcp_json_as_number(const mcp_json_t* j) {
    assert(j && j->type == MCP_JSON_NUMBER);
    return j->u.n;
}

const char* mcp_json_as_string(const mcp_json_t* j, size_t* out_len) {
    if (!j || j->type != MCP_JSON_STRING) return nullptr;
    if (out_len) *out_len = j->u.s.len;
    return j->u.s.data;
}

size_t mcp_json_array_size(const mcp_json_t* j) {
    assert(j && j->type == MCP_JSON_ARRAY);
    return j->u.arr.len;
}

const mcp_json_t* mcp_json_array_get(const mcp_json_t* j, size_t i) {
    assert(j && j->type == MCP_JSON_ARRAY);
    if (i >= j->u.arr.len) return nullptr;
    return j->u.arr.items[i];
}

static void arr_reserve(mcp_json_t* j, size_t want) {
    if (j->u.arr.cap >= want) return;
    size_t cap = j->u.arr.cap ? j->u.arr.cap : 4;
    while (cap < want) cap *= 2;
    j->u.arr.items = (mcp_json_t**)xrealloc(j->u.arr.items, cap * sizeof *j->u.arr.items);
    j->u.arr.cap = cap;
}

mcp_status_t mcp_json_array_append(mcp_json_t* arr, mcp_json_t* v) {
    assert(arr && arr->type == MCP_JSON_ARRAY);
    assert(v);
    arr_reserve(arr, arr->u.arr.len + 1);
    arr->u.arr.items[arr->u.arr.len++] = v;
    return MCP_OK;
}

size_t mcp_json_object_size(const mcp_json_t* j) {
    assert(j && j->type == MCP_JSON_OBJECT);
    return j->u.obj.len;
}

const char* mcp_json_object_key_at(const mcp_json_t* j, size_t i) {
    assert(j && j->type == MCP_JSON_OBJECT);
    if (i >= j->u.obj.len) return nullptr;
    return j->u.obj.items[i].key;
}

const mcp_json_t* mcp_json_object_value_at(const mcp_json_t* j, size_t i) {
    assert(j && j->type == MCP_JSON_OBJECT);
    if (i >= j->u.obj.len) return nullptr;
    return j->u.obj.items[i].value;
}

const mcp_json_t* mcp_json_object_get(const mcp_json_t* j, const char* key) {
    assert(j && j->type == MCP_JSON_OBJECT && key);
    size_t klen = strlen(key);
    for (size_t i = 0; i < j->u.obj.len; ++i) {
        if (j->u.obj.items[i].key_len == klen &&
            memcmp(j->u.obj.items[i].key, key, klen) == 0) {
            return j->u.obj.items[i].value;
        }
    }
    return nullptr;
}

static void obj_reserve(mcp_json_t* j, size_t want) {
    if (j->u.obj.cap >= want) return;
    size_t cap = j->u.obj.cap ? j->u.obj.cap : 4;
    while (cap < want) cap *= 2;
    j->u.obj.items = (struct mcp_json_object_entry*)xrealloc(
        j->u.obj.items, cap * sizeof *j->u.obj.items);
    j->u.obj.cap = cap;
}

mcp_status_t mcp_json_object_set(mcp_json_t* obj, const char* key, mcp_json_t* v) {
    assert(obj && obj->type == MCP_JSON_OBJECT && key && v);
    size_t klen = strlen(key);
    /* Replace existing */
    for (size_t i = 0; i < obj->u.obj.len; ++i) {
        if (obj->u.obj.items[i].key_len == klen &&
            memcmp(obj->u.obj.items[i].key, key, klen) == 0) {
            mcp_json_free(obj->u.obj.items[i].value);
            obj->u.obj.items[i].value = v;
            return MCP_OK;
        }
    }
    obj_reserve(obj, obj->u.obj.len + 1);
    struct mcp_json_object_entry* e = &obj->u.obj.items[obj->u.obj.len++];
    e->key     = xstrndup(key, klen);
    e->key_len = klen;
    e->value   = v;
    return MCP_OK;
}

/* ========================================================================= */
/* Parser                                                                    */
/* ========================================================================= */

typedef struct {
    const char* src;
    size_t      len;
    size_t      pos;
    char*       err;  /* malloc'ed message or NULL */
} parser_t;

__attribute__((format(printf, 2, 3)))
static void p_fail(parser_t* p, const char* fmt, ...) {
    if (p->err) return;  /* keep first error */
    char  buf[256];
    va_list ap;
    va_start(ap, fmt);
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wformat-nonliteral"
    int n = vsnprintf(buf, sizeof buf, fmt, ap);
#pragma GCC diagnostic pop
    va_end(ap);
    if (n < 0) n = 0;
    char* msg = (char*)xmalloc((size_t)n + 64);
    snprintf(msg, (size_t)n + 64, "%s (at byte %zu)", buf, p->pos);
    p->err = msg;
}

static void p_skip_ws(parser_t* p) {
    while (p->pos < p->len) {
        char c = p->src[p->pos];
        if (c == ' ' || c == '\t' || c == '\n' || c == '\r') p->pos++;
        else break;
    }
}

static bool p_match(parser_t* p, const char* lit) {
    size_t n = strlen(lit);
    if (p->pos + n > p->len) return false;
    if (memcmp(p->src + p->pos, lit, n) != 0) return false;
    p->pos += n;
    return true;
}

static mcp_json_t* p_value(parser_t* p);

/* Parse a JSON string starting after the opening quote. On success
 * advances past the closing quote and returns a freshly allocated
 * NUL-terminated UTF-8 buffer; *out_len receives byte length. */
static char* p_string_raw(parser_t* p, size_t* out_len) {
    /* Expect current char to be the opening '"' -- caller consumed it. */
    size_t cap   = 16;
    size_t len   = 0;
    char*  buf   = (char*)xmalloc(cap);

    while (p->pos < p->len) {
        unsigned char c = (unsigned char)p->src[p->pos++];
        if (c == '"') {
            if (len + 1 > cap) { cap = len + 1; buf = (char*)xrealloc(buf, cap); }
            buf[len] = '\0';
            *out_len = len;
            return buf;
        }
        if (c == '\\') {
            if (p->pos >= p->len) { p_fail(p, "unterminated escape"); goto fail; }
            unsigned char e = (unsigned char)p->src[p->pos++];
            char  out_bytes[4];
            size_t out_n = 0;
            switch (e) {
            case '"':  out_bytes[0] = '"';  out_n = 1; break;
            case '\\': out_bytes[0] = '\\'; out_n = 1; break;
            case '/':  out_bytes[0] = '/';  out_n = 1; break;
            case 'b':  out_bytes[0] = '\b'; out_n = 1; break;
            case 'f':  out_bytes[0] = '\f'; out_n = 1; break;
            case 'n':  out_bytes[0] = '\n'; out_n = 1; break;
            case 'r':  out_bytes[0] = '\r'; out_n = 1; break;
            case 't':  out_bytes[0] = '\t'; out_n = 1; break;
            case 'u': {
                if (p->pos + 4 > p->len) { p_fail(p, "short \\u escape"); goto fail; }
                uint32_t cp = 0;
                for (int i = 0; i < 4; ++i) {
                    unsigned char h = (unsigned char)p->src[p->pos++];
                    uint32_t d;
                    if      (h >= '0' && h <= '9') d = (uint32_t)(h - '0');
                    else if (h >= 'a' && h <= 'f') d = (uint32_t)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') d = (uint32_t)(h - 'A' + 10);
                    else { p_fail(p, "invalid hex in \\u"); goto fail; }
                    cp = (cp << 4) | d;
                }
                /* Surrogate pair handling */
                if (cp >= 0xD800 && cp <= 0xDBFF) {
                    if (p->pos + 6 > p->len ||
                        p->src[p->pos] != '\\' || p->src[p->pos + 1] != 'u') {
                        p_fail(p, "unpaired high surrogate"); goto fail;
                    }
                    p->pos += 2;
                    uint32_t lo = 0;
                    for (int i = 0; i < 4; ++i) {
                        unsigned char h = (unsigned char)p->src[p->pos++];
                        uint32_t d;
                        if      (h >= '0' && h <= '9') d = (uint32_t)(h - '0');
                        else if (h >= 'a' && h <= 'f') d = (uint32_t)(h - 'a' + 10);
                        else if (h >= 'A' && h <= 'F') d = (uint32_t)(h - 'A' + 10);
                        else { p_fail(p, "invalid hex in \\u low surrogate"); goto fail; }
                        lo = (lo << 4) | d;
                    }
                    if (lo < 0xDC00 || lo > 0xDFFF) {
                        p_fail(p, "bad low surrogate"); goto fail;
                    }
                    cp = 0x10000u + (((cp - 0xD800u) << 10) | (lo - 0xDC00u));
                } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                    p_fail(p, "unpaired low surrogate"); goto fail;
                }
                /* UTF-8 encode */
                if (cp < 0x80) {
                    out_bytes[0] = (char)cp;
                    out_n = 1;
                } else if (cp < 0x800) {
                    out_bytes[0] = (char)(0xC0u | (cp >> 6));
                    out_bytes[1] = (char)(0x80u | (cp & 0x3Fu));
                    out_n = 2;
                } else if (cp < 0x10000) {
                    out_bytes[0] = (char)(0xE0u | (cp >> 12));
                    out_bytes[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
                    out_bytes[2] = (char)(0x80u | (cp & 0x3Fu));
                    out_n = 3;
                } else {
                    out_bytes[0] = (char)(0xF0u | (cp >> 18));
                    out_bytes[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
                    out_bytes[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
                    out_bytes[3] = (char)(0x80u | (cp & 0x3Fu));
                    out_n = 4;
                }
                break;
            }
            default:
                p_fail(p, "invalid escape \\%c", (char)e);
                goto fail;
            }
            while (len + out_n + 1 > cap) { cap *= 2; buf = (char*)xrealloc(buf, cap); }
            memcpy(buf + len, out_bytes, out_n);
            len += out_n;
            continue;
        }
        if (c < 0x20) {
            p_fail(p, "unescaped control 0x%02X in string", c);
            goto fail;
        }
        if (len + 2 > cap) { cap *= 2; buf = (char*)xrealloc(buf, cap); }
        buf[len++] = (char)c;
    }
    p_fail(p, "unterminated string");
fail:
    free(buf);
    return nullptr;
}

static mcp_json_t* p_string(parser_t* p) {
    assert(p->pos < p->len && p->src[p->pos] == '"');
    p->pos++;
    size_t len = 0;
    char*  buf = p_string_raw(p, &len);
    if (!buf) return nullptr;
    /* Wrap without copying */
    mcp_json_t* j = alloc_node(MCP_JSON_STRING);
    j->u.s.data = buf;
    j->u.s.len  = len;
    return j;
}

static mcp_json_t* p_number(parser_t* p) {
    size_t start = p->pos;
    if (p->src[p->pos] == '-') p->pos++;
    while (p->pos < p->len && isdigit((unsigned char)p->src[p->pos])) p->pos++;
    if (p->pos < p->len && p->src[p->pos] == '.') {
        p->pos++;
        while (p->pos < p->len && isdigit((unsigned char)p->src[p->pos])) p->pos++;
    }
    if (p->pos < p->len && (p->src[p->pos] == 'e' || p->src[p->pos] == 'E')) {
        p->pos++;
        if (p->pos < p->len && (p->src[p->pos] == '+' || p->src[p->pos] == '-')) p->pos++;
        while (p->pos < p->len && isdigit((unsigned char)p->src[p->pos])) p->pos++;
    }
    size_t n = p->pos - start;
    if (n == 0) { p_fail(p, "expected number"); return nullptr; }
    char  tmp_buf[64];
    char* tmp = tmp_buf;
    if (n + 1 > sizeof tmp_buf) tmp = (char*)xmalloc(n + 1);
    memcpy(tmp, p->src + start, n);
    tmp[n] = '\0';
    errno = 0;
    char*  end = nullptr;
    double d   = strtod(tmp, &end);
    bool   ok  = (end == tmp + n) && errno == 0;
    if (tmp != tmp_buf) free(tmp);
    if (!ok) { p_fail(p, "malformed number"); return nullptr; }
    return mcp_json_new_number(d);
}

static mcp_json_t* p_array(parser_t* p) {
    assert(p->src[p->pos] == '[');
    p->pos++;
    mcp_json_t* arr = mcp_json_new_array();
    p_skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == ']') { p->pos++; return arr; }
    for (;;) {
        p_skip_ws(p);
        mcp_json_t* v = p_value(p);
        if (!v) { mcp_json_free(arr); return nullptr; }
        (void)mcp_json_array_append(arr, v);
        p_skip_ws(p);
        if (p->pos >= p->len) { p_fail(p, "unterminated array"); mcp_json_free(arr); return nullptr; }
        if (p->src[p->pos] == ',') { p->pos++; continue; }
        if (p->src[p->pos] == ']') { p->pos++; return arr; }
        p_fail(p, "expected ',' or ']' in array");
        mcp_json_free(arr);
        return nullptr;
    }
}

static mcp_json_t* p_object(parser_t* p) {
    assert(p->src[p->pos] == '{');
    p->pos++;
    mcp_json_t* obj = mcp_json_new_object();
    p_skip_ws(p);
    if (p->pos < p->len && p->src[p->pos] == '}') { p->pos++; return obj; }
    for (;;) {
        p_skip_ws(p);
        if (p->pos >= p->len || p->src[p->pos] != '"') {
            p_fail(p, "expected string key");
            mcp_json_free(obj);
            return nullptr;
        }
        p->pos++;
        size_t klen = 0;
        char*  k    = p_string_raw(p, &klen);
        if (!k) { mcp_json_free(obj); return nullptr; }
        p_skip_ws(p);
        if (p->pos >= p->len || p->src[p->pos] != ':') {
            p_fail(p, "expected ':' after key");
            free(k);
            mcp_json_free(obj);
            return nullptr;
        }
        p->pos++;
        p_skip_ws(p);
        mcp_json_t* v = p_value(p);
        if (!v) { free(k); mcp_json_free(obj); return nullptr; }

        /* Insert without duplicate key check: the parser accepts duplicate
         * keys per RFC 8259, but later duplicates must override earlier. */
        obj_reserve(obj, obj->u.obj.len + 1);
        struct mcp_json_object_entry* e = &obj->u.obj.items[obj->u.obj.len++];
        e->key     = k;
        e->key_len = klen;
        e->value   = v;

        p_skip_ws(p);
        if (p->pos >= p->len) { p_fail(p, "unterminated object"); mcp_json_free(obj); return nullptr; }
        if (p->src[p->pos] == ',') { p->pos++; continue; }
        if (p->src[p->pos] == '}') { p->pos++; return obj; }
        p_fail(p, "expected ',' or '}' in object");
        mcp_json_free(obj);
        return nullptr;
    }
}

static mcp_json_t* p_value(parser_t* p) {
    p_skip_ws(p);
    if (p->pos >= p->len) { p_fail(p, "unexpected end of input"); return nullptr; }
    char c = p->src[p->pos];
    if (c == '"') return p_string(p);
    if (c == '{') return p_object(p);
    if (c == '[') return p_array(p);
    if (c == '-' || (c >= '0' && c <= '9')) return p_number(p);
    if (p_match(p, "true"))  return mcp_json_new_bool(true);
    if (p_match(p, "false")) return mcp_json_new_bool(false);
    if (p_match(p, "null"))  return mcp_json_new_null();
    p_fail(p, "unexpected char '%c'", c);
    return nullptr;
}

mcp_json_t* mcp_json_parse(const char* src, size_t len, char** err) {
    assert(src != nullptr || len == 0);
    parser_t p = { .src = src, .len = len, .pos = 0, .err = nullptr };
    mcp_json_t* v = p_value(&p);
    if (v) {
        p_skip_ws(&p);
        if (p.pos != p.len) {
            p_fail(&p, "trailing garbage");
            mcp_json_free(v);
            v = nullptr;
        }
    }
    if (err) *err = p.err; else free(p.err);
    return v;
}

/* ========================================================================= */
/* Serializer                                                                */
/* ========================================================================= */

typedef struct {
    char*  buf;
    size_t len;
    size_t cap;
} sbuf_t;

static void sb_init(sbuf_t* b) {
    b->cap = 64;
    b->len = 0;
    b->buf = (char*)xmalloc(b->cap);
    b->buf[0] = '\0';
}

static void sb_reserve(sbuf_t* b, size_t need) {
    if (b->len + need + 1 <= b->cap) return;
    size_t c = b->cap ? b->cap : 64;
    while (b->len + need + 1 > c) c *= 2;
    b->buf = (char*)xrealloc(b->buf, c);
    b->cap = c;
}

static void sb_putc(sbuf_t* b, char c) {
    sb_reserve(b, 1);
    b->buf[b->len++] = c;
    b->buf[b->len]   = '\0';
}

static void sb_puts_n(sbuf_t* b, const char* s, size_t n) {
    sb_reserve(b, n);
    memcpy(b->buf + b->len, s, n);
    b->len += n;
    b->buf[b->len] = '\0';
}

static void sb_puts(sbuf_t* b, const char* s) { sb_puts_n(b, s, strlen(s)); }

static void sb_write_escaped_string(sbuf_t* b, const char* s, size_t n) {
    sb_putc(b, '"');
    for (size_t i = 0; i < n; ++i) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"':  sb_puts_n(b, "\\\"", 2); break;
        case '\\': sb_puts_n(b, "\\\\", 2); break;
        case '\b': sb_puts_n(b, "\\b", 2);  break;
        case '\f': sb_puts_n(b, "\\f", 2);  break;
        case '\n': sb_puts_n(b, "\\n", 2);  break;
        case '\r': sb_puts_n(b, "\\r", 2);  break;
        case '\t': sb_puts_n(b, "\\t", 2);  break;
        default:
            if (c < 0x20) {
                char esc[8];
                int  en = snprintf(esc, sizeof esc, "\\u%04x", c);
                assert(en == 6);
                sb_puts_n(b, esc, 6);
            } else {
                /* Pass through UTF-8 bytes untouched. */
                sb_putc(b, (char)c);
            }
            break;
        }
    }
    sb_putc(b, '"');
}

static void sb_write_number(sbuf_t* b, double n) {
    if (!isfinite(n)) {
        /* JSON has no NaN/Inf. Emit "null" to keep output valid. */
        sb_puts_n(b, "null", 4);
        return;
    }
    /* Integer fast path (avoids "12.0" when "12" would do). */
    if (n == (double)(long long)n && n >= -9.2233720368547758e18 && n <= 9.2233720368547758e18) {
        char   tmp[32];
        int    k = snprintf(tmp, sizeof tmp, "%" PRId64, (int64_t)n);
        assert(k > 0 && k < (int)sizeof tmp);
        sb_puts_n(b, tmp, (size_t)k);
        return;
    }
    char tmp[32];
    int  k = snprintf(tmp, sizeof tmp, "%.17g", n);
    assert(k > 0 && k < (int)sizeof tmp);
    sb_puts_n(b, tmp, (size_t)k);
}

static void print_rec(sbuf_t* b, const mcp_json_t* j) {
    if (!j || j->type == MCP_JSON_NULL) { sb_puts_n(b, "null", 4); return; }
    switch (j->type) {
    case MCP_JSON_NULL:   sb_puts_n(b, "null", 4); break;
    case MCP_JSON_BOOL:   sb_puts(b, j->u.b ? "true" : "false"); break;
    case MCP_JSON_NUMBER: sb_write_number(b, j->u.n); break;
    case MCP_JSON_STRING: sb_write_escaped_string(b, j->u.s.data, j->u.s.len); break;
    case MCP_JSON_ARRAY:
        sb_putc(b, '[');
        for (size_t i = 0; i < j->u.arr.len; ++i) {
            if (i) sb_putc(b, ',');
            print_rec(b, j->u.arr.items[i]);
        }
        sb_putc(b, ']');
        break;
    case MCP_JSON_OBJECT:
        sb_putc(b, '{');
        for (size_t i = 0; i < j->u.obj.len; ++i) {
            if (i) sb_putc(b, ',');
            sb_write_escaped_string(b, j->u.obj.items[i].key, j->u.obj.items[i].key_len);
            sb_putc(b, ':');
            print_rec(b, j->u.obj.items[i].value);
        }
        sb_putc(b, '}');
        break;
    }
}

char* mcp_json_print(const mcp_json_t* j) {
    sbuf_t b;
    sb_init(&b);
    print_rec(&b, j);
    return b.buf;
}
