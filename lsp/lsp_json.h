#ifndef VEX_LSP_JSON_H
#define VEX_LSP_JSON_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/**
 * JSON value kind tag.
 */
typedef enum VexJsonKind {
    VEX_JSON_NULL   = 0,
    VEX_JSON_BOOL   = 1,
    VEX_JSON_INT    = 2,
    VEX_JSON_DOUBLE = 3,
    VEX_JSON_STRING = 4,
    VEX_JSON_ARRAY  = 5,
    VEX_JSON_OBJECT = 6
} VexJsonKind;

typedef struct VexJsonVal VexJsonVal;

/**
 * Single key-value pair inside a JSON object.
 *
 * char *key       - arena-owned NUL-terminated member name
 * VexJsonVal *val - arena-owned member value
 */
typedef struct VexJsonPair {
    char       *key;
    VexJsonVal *val;
} VexJsonPair;

/**
 * Parsed JSON value node backed by a VexJsonArena.
 *
 * VexJsonKind kind - active union discriminator
 */
struct VexJsonVal {
    VexJsonKind kind;
    union {
        bool    boolVal;
        int64_t intVal;
        double  doubleVal;
        struct {
            char  *data;
            size_t len;
        } str;
        struct {
            VexJsonVal **items;
            size_t       count;
        } arr;
        struct {
            VexJsonPair *pairs;
            size_t       count;
        } obj;
    } as;
};

/**
 * Single bump slab for VexJsonArena.
 *
 * uint8_t *base              - slab storage
 * size_t offset              - current bump cursor
 * size_t cap                 - slab capacity in bytes
 * struct VexJsonSlab *next   - previous slab in chain
 */
typedef struct VexJsonSlab {
    uint8_t            *base;
    size_t              offset;
    size_t              cap;
    struct VexJsonSlab *next;
} VexJsonSlab;

/**
 * Growable bump allocator for parsed JSON trees.
 *
 * VexJsonSlab *head - active slab
 */
typedef struct VexJsonArena {
    VexJsonSlab *head;
} VexJsonArena;

/**
 * Growable UTF-8 string builder for JSON output.
 *
 * char *data - heap-allocated byte buffer
 * size_t len - current length excluding NUL
 * size_t cap - allocated capacity
 */
typedef struct VexJsonBuf {
    char  *data;
    size_t len;
    size_t cap;
} VexJsonBuf;

/**
 * Internal recursive-descent JSON parser state.
 *
 * VexJsonArena *arena - backing arena for parsed nodes
 * const char *src     - input UTF-8 JSON buffer
 * size_t len          - input byte length
 * size_t pos          - current byte offset
 * uint32_t depth      - nesting depth guard
 */
typedef struct VexJsonParser {
    VexJsonArena *arena;
    const char   *src;
    size_t        len;
    size_t        pos;
    uint32_t      depth;
} VexJsonParser;

/**
 * Initializes a JSON bump arena.
 * @param arena arena to initialize
 * @param cap   initial slab capacity in bytes (0 uses 64 KiB)
 * @return true on success
 */
bool vex_json_arena_init(VexJsonArena *arena, size_t cap);

/**
 * Releases all slabs owned by arena.
 * @param arena arena to destroy
 */
void vex_json_arena_destroy(VexJsonArena *arena);

/**
 * Parses a JSON document into a tree owned by arena.
 * @param arena arena receiving all parsed nodes and strings
 * @param src   UTF-8 JSON buffer
 * @param len   byte length of src
 * @return root value or nullptr on syntax error
 */
VexJsonVal *vex_json_parse(VexJsonArena *arena, const char *src, size_t len);

/**
 * Looks up a field on a JSON object value by exact key.
 * @param obj JSON object value (may be nullptr)
 * @param key field name
 * @return matching value or nullptr
 */
const VexJsonVal *vex_json_obj_get(const VexJsonVal *obj, const char *key);

/**
 * Returns the C string inside a JSON string value, or fallback when not a string.
 * @param val      JSON value (may be nullptr)
 * @param fallback default string when val is not VEX_JSON_STRING
 * @return string pointer
 */
const char *vex_json_as_str(const VexJsonVal *val, const char *fallback);

/**
 * Returns the integer inside a JSON int/double value, or fallback otherwise.
 * @param val      JSON value (may be nullptr)
 * @param fallback default value
 * @return integer value
 */
int64_t vex_json_as_int(const VexJsonVal *val, int64_t fallback);

/**
 * Initializes a growable JSON output buffer.
 * @param buf buffer to initialize
 * @return true on success
 */
bool vex_jbuf_init(VexJsonBuf *buf);

/**
 * Releases memory owned by buf.
 * @param buf buffer to free
 */
void vex_jbuf_free(VexJsonBuf *buf);

/**
 * Appends raw bytes to buf.
 * @param buf  output buffer
 * @param data bytes to append
 * @param len  byte length
 * @return true on success
 */
bool vex_jbuf_raw(VexJsonBuf *buf, const char *data, size_t len);

/**
 * Appends a NUL-terminated raw JSON fragment to buf.
 * @param buf output buffer
 * @param s   raw string
 * @return true on success
 */
bool vex_jbuf_cstr(VexJsonBuf *buf, const char *s);

/**
 * Appends a JSON-escaped quoted string to buf.
 * @param buf output buffer
 * @param s   input string (nullptr emits empty quotes)
 * @return true on success
 */
bool vex_jbuf_str(VexJsonBuf *buf, const char *s);

/**
 * Appends a signed 64-bit integer to buf.
 * @param buf output buffer
 * @param v   integer value
 * @return true on success
 */
bool vex_jbuf_int(VexJsonBuf *buf, int64_t v);

/**
 * Appends a JSON-RPC request ID value (integer, string, or null) to buf.
 * @param buf output buffer
 * @param id  parsed ID value (may be nullptr)
 * @return true on success
 */
bool vex_jbuf_id(VexJsonBuf *buf, const VexJsonVal *id);

/**
 * Reads one Content-Length framed LSP JSON-RPC payload from stream.
 * @param in     input FILE stream (typically stdin)
 * @param outBuf receives malloc-allocated payload bytes (caller frees)
 * @param outLen receives byte length
 * @return true when a complete message was read, false on EOF or framing error
 */
bool vex_lsp_read_message(FILE *in, char **outBuf, size_t *outLen);

/**
 * Writes one Content-Length framed LSP JSON-RPC payload to stream and flushes.
 * @param out  output FILE stream (typically stdout)
 * @param data JSON payload bytes
 * @param len  byte length
 * @return true on success
 */
bool vex_lsp_write_message(FILE *out, const char *data, size_t len);

#endif
