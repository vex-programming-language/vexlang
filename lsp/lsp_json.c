#include "lsp_json.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static VexJsonSlab *vex_json_slab_new(size_t cap)
{
    VexJsonSlab *slab = (VexJsonSlab *) malloc(sizeof(VexJsonSlab));
    if (!slab) {
        return nullptr;
    }
    uint8_t *mem = (uint8_t *) calloc(1u, cap);
    if (!mem) {
        free(slab);
        return nullptr;
    }
    (*slab).base = mem;
    (*slab).offset = 0u;
    (*slab).cap = cap;
    (*slab).next = nullptr;
    return slab;
}

bool vex_json_arena_init(VexJsonArena *arena, size_t cap)
{
    if (!arena) {
        return false;
    }
    size_t useCap = cap > 0u ? cap : (64u * 1024u);
    (*arena).head = vex_json_slab_new(useCap);
    return (*arena).head != nullptr;
}

void vex_json_arena_destroy(VexJsonArena *arena)
{
    if (!arena) {
        return;
    }
    VexJsonSlab *cur = (*arena).head;
    while (cur) {
        VexJsonSlab *next = (*cur).next;
        free((*cur).base);
        free(cur);
        cur = next;
    }
    (*arena).head = nullptr;
}

static void *vex_json_alloc(VexJsonArena *arena, size_t sz)
{
    size_t aligned = (sz + 15u) & ~((size_t) 15u);
    if (aligned == 0u) {
        aligned = 16u;
    }
    VexJsonSlab *head = (*arena).head;
    if (!head || (*head).offset + aligned > (*head).cap) {
        size_t nextCap = head ? (*head).cap * 2u : (64u * 1024u);
        if (nextCap < aligned) {
            nextCap = aligned;
        }
        VexJsonSlab *fresh = vex_json_slab_new(nextCap);
        if (!fresh) {
            return nullptr;
        }
        (*fresh).next = head;
        (*arena).head = fresh;
        head = fresh;
    }
    void *ptr = (*head).base + (*head).offset;
    (*head).offset = (*head).offset + aligned;
    return ptr;
}

static void vex_json_skip_ws(VexJsonParser *p)
{
    while ((*p).pos < (*p).len) {
        char c = (*p).src[(*p).pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            (*p).pos = (*p).pos + 1u;
        } else {
            break;
        }
    }
}

static int vex_hex_val(char c)
{
    if (c >= '0' && c <= '9') {
        return (int) (c - '0');
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (int) (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (int) (c - 'A');
    }
    return -1;
}

static char *vex_json_parse_string_raw(VexJsonParser *p, size_t *outLen)
{
    if ((*p).pos >= (*p).len || (*p).src[(*p).pos] != '"') {
        return nullptr;
    }
    (*p).pos = (*p).pos + 1u;
    size_t start = (*p).pos;
    size_t cap = 64u;
    size_t len = 0u;
    char *tmp = (char *) malloc(cap);
    if (!tmp) {
        return nullptr;
    }

    while ((*p).pos < (*p).len) {
        char c = (*p).src[(*p).pos];
        (*p).pos = (*p).pos + 1u;
        if (c == '"') {
            char *out = (char *) vex_json_alloc((*p).arena, len + 1u);
            if (!out) {
                free(tmp);
                return nullptr;
            }
            if (len > 0u) {
                memcpy(out, tmp, len);
            }
            out[len] = '\0';
            free(tmp);
            if (outLen) {
                *outLen = len;
            }
            return out;
        }
        if (len + 8u >= cap) {
            cap = cap * 2u;
            char *grown = (char *) realloc(tmp, cap);
            if (!grown) {
                free(tmp);
                return nullptr;
            }
            tmp = grown;
        }
        if (c == '\\') {
            if ((*p).pos >= (*p).len) {
                free(tmp);
                return nullptr;
            }
            char esc = (*p).src[(*p).pos];
            (*p).pos = (*p).pos + 1u;
            if (esc == '"' || esc == '\\' || esc == '/') {
                tmp[len] = esc;
                len = len + 1u;
            } else if (esc == 'b') {
                tmp[len] = '\b';
                len = len + 1u;
            } else if (esc == 'f') {
                tmp[len] = '\f';
                len = len + 1u;
            } else if (esc == 'n') {
                tmp[len] = '\n';
                len = len + 1u;
            } else if (esc == 'r') {
                tmp[len] = '\r';
                len = len + 1u;
            } else if (esc == 't') {
                tmp[len] = '\t';
                len = len + 1u;
            } else if (esc == 'u') {
                if ((*p).pos + 4u > (*p).len) {
                    free(tmp);
                    return nullptr;
                }
                uint32_t cp = 0u;
                for (int i = 0; i < 4; i++) {
                    int h = vex_hex_val((*p).src[(*p).pos + (size_t) i]);
                    if (h < 0) {
                        free(tmp);
                        return nullptr;
                    }
                    cp = (cp << 4u) | (uint32_t) h;
                }
                (*p).pos = (*p).pos + 4u;
                if (cp < 0x80u) {
                    tmp[len] = (char) cp;
                    len = len + 1u;
                } else if (cp < 0x800u) {
                    tmp[len] = (char) (0xC0u | (cp >> 6u));
                    tmp[len + 1u] = (char) (0x80u | (cp & 0x3Fu));
                    len = len + 2u;
                } else {
                    tmp[len] = (char) (0xE0u | (cp >> 12u));
                    tmp[len + 1u] = (char) (0x80u | ((cp >> 6u) & 0x3Fu));
                    tmp[len + 2u] = (char) (0x80u | (cp & 0x3Fu));
                    len = len + 3u;
                }
            } else {
                tmp[len] = esc;
                len = len + 1u;
            }
        } else {
            tmp[len] = c;
            len = len + 1u;
        }
    }

    (void) start;
    free(tmp);
    return nullptr;
}

static VexJsonVal *vex_json_parse_val(VexJsonParser *p);

static VexJsonVal *vex_json_parse_array(VexJsonParser *p)
{
    (*p).pos = (*p).pos + 1u;
    vex_json_skip_ws(p);

    VexJsonVal *v = (VexJsonVal *) vex_json_alloc((*p).arena, sizeof(VexJsonVal));
    if (!v) {
        return nullptr;
    }
    (*v).kind = VEX_JSON_ARRAY;

    if ((*p).pos < (*p).len && (*p).src[(*p).pos] == ']') {
        (*p).pos = (*p).pos + 1u;
        return v;
    }

    size_t cap = 8u;
    size_t count = 0u;
    VexJsonVal **tmp = (VexJsonVal **) malloc(cap * sizeof(VexJsonVal *));
    if (!tmp) {
        return nullptr;
    }

    while ((*p).pos < (*p).len) {
        VexJsonVal *elem = vex_json_parse_val(p);
        if (!elem) {
            free(tmp);
            return nullptr;
        }
        if (count == cap) {
            cap = cap * 2u;
            VexJsonVal **grown = (VexJsonVal **) realloc(tmp, cap * sizeof(VexJsonVal *));
            if (!grown) {
                free(tmp);
                return nullptr;
            }
            tmp = grown;
        }
        tmp[count] = elem;
        count = count + 1u;

        vex_json_skip_ws(p);
        if ((*p).pos < (*p).len && (*p).src[(*p).pos] == ',') {
            (*p).pos = (*p).pos + 1u;
            vex_json_skip_ws(p);
            continue;
        }
        if ((*p).pos < (*p).len && (*p).src[(*p).pos] == ']') {
            (*p).pos = (*p).pos + 1u;
            VexJsonVal **items = (VexJsonVal **) vex_json_alloc((*p).arena, count * sizeof(VexJsonVal *));
            if (!items) {
                free(tmp);
                return nullptr;
            }
            memcpy(items, tmp, count * sizeof(VexJsonVal *));
            free(tmp);
            (*v).as.arr.items = items;
            (*v).as.arr.count = count;
            return v;
        }
        free(tmp);
        return nullptr;
    }

    free(tmp);
    return nullptr;
}

static VexJsonVal *vex_json_parse_object(VexJsonParser *p)
{
    (*p).pos = (*p).pos + 1u;
    vex_json_skip_ws(p);

    VexJsonVal *v = (VexJsonVal *) vex_json_alloc((*p).arena, sizeof(VexJsonVal));
    if (!v) {
        return nullptr;
    }
    (*v).kind = VEX_JSON_OBJECT;

    if ((*p).pos < (*p).len && (*p).src[(*p).pos] == '}') {
        (*p).pos = (*p).pos + 1u;
        return v;
    }

    size_t cap = 8u;
    size_t count = 0u;
    VexJsonPair *tmp = (VexJsonPair *) malloc(cap * sizeof(VexJsonPair));
    if (!tmp) {
        return nullptr;
    }

    while ((*p).pos < (*p).len) {
        vex_json_skip_ws(p);
        char *key = vex_json_parse_string_raw(p, nullptr);
        if (!key) {
            free(tmp);
            return nullptr;
        }
        vex_json_skip_ws(p);
        if ((*p).pos >= (*p).len || (*p).src[(*p).pos] != ':') {
            free(tmp);
            return nullptr;
        }
        (*p).pos = (*p).pos + 1u;
        VexJsonVal *val = vex_json_parse_val(p);
        if (!val) {
            free(tmp);
            return nullptr;
        }
        if (count == cap) {
            cap = cap * 2u;
            VexJsonPair *grown = (VexJsonPair *) realloc(tmp, cap * sizeof(VexJsonPair));
            if (!grown) {
                free(tmp);
                return nullptr;
            }
            tmp = grown;
        }
        tmp[count].key = key;
        tmp[count].val = val;
        count = count + 1u;

        vex_json_skip_ws(p);
        if ((*p).pos < (*p).len && (*p).src[(*p).pos] == ',') {
            (*p).pos = (*p).pos + 1u;
            continue;
        }
        if ((*p).pos < (*p).len && (*p).src[(*p).pos] == '}') {
            (*p).pos = (*p).pos + 1u;
            VexJsonPair *pairs = (VexJsonPair *) vex_json_alloc((*p).arena, count * sizeof(VexJsonPair));
            if (!pairs) {
                free(tmp);
                return nullptr;
            }
            memcpy(pairs, tmp, count * sizeof(VexJsonPair));
            free(tmp);
            (*v).as.obj.pairs = pairs;
            (*v).as.obj.count = count;
            return v;
        }
        free(tmp);
        return nullptr;
    }

    free(tmp);
    return nullptr;
}

static VexJsonVal *vex_json_parse_number(VexJsonParser *p)
{
    size_t start = (*p).pos;
    bool isFloat = false;
    if ((*p).pos < (*p).len && (*p).src[(*p).pos] == '-') {
        (*p).pos = (*p).pos + 1u;
    }
    while ((*p).pos < (*p).len && isdigit((unsigned char) (*p).src[(*p).pos])) {
        (*p).pos = (*p).pos + 1u;
    }
    if ((*p).pos < (*p).len && (*p).src[(*p).pos] == '.') {
        isFloat = true;
        (*p).pos = (*p).pos + 1u;
        while ((*p).pos < (*p).len && isdigit((unsigned char) (*p).src[(*p).pos])) {
            (*p).pos = (*p).pos + 1u;
        }
    }
    if ((*p).pos < (*p).len && ((*p).src[(*p).pos] == 'e' || (*p).src[(*p).pos] == 'E')) {
        isFloat = true;
        (*p).pos = (*p).pos + 1u;
        if ((*p).pos < (*p).len && ((*p).src[(*p).pos] == '+' || (*p).src[(*p).pos] == '-')) {
            (*p).pos = (*p).pos + 1u;
        }
        while ((*p).pos < (*p).len && isdigit((unsigned char) (*p).src[(*p).pos])) {
            (*p).pos = (*p).pos + 1u;
        }
    }

    size_t nlen = (*p).pos - start;
    if (nlen == 0u || nlen >= 128u) {
        return nullptr;
    }
    char numBuf[128];
    memcpy(numBuf, (*p).src + start, nlen);
    numBuf[nlen] = '\0';

    VexJsonVal *v = (VexJsonVal *) vex_json_alloc((*p).arena, sizeof(VexJsonVal));
    if (!v) {
        return nullptr;
    }
    if (isFloat) {
        (*v).kind = VEX_JSON_DOUBLE;
        (*v).as.doubleVal = strtod(numBuf, nullptr);
    } else {
        (*v).kind = VEX_JSON_INT;
        (*v).as.intVal = (int64_t) strtoll(numBuf, nullptr, 10);
    }
    return v;
}

static VexJsonVal *vex_json_parse_val(VexJsonParser *p)
{
    if ((*p).depth > 128u) {
        return nullptr;
    }
    vex_json_skip_ws(p);
    if ((*p).pos >= (*p).len) {
        return nullptr;
    }
    char c = (*p).src[(*p).pos];
    if (c == '"') {
        size_t slen = 0u;
        char *s = vex_json_parse_string_raw(p, &slen);
        if (!s) {
            return nullptr;
        }
        VexJsonVal *v = (VexJsonVal *) vex_json_alloc((*p).arena, sizeof(VexJsonVal));
        if (!v) {
            return nullptr;
        }
        (*v).kind = VEX_JSON_STRING;
        (*v).as.str.data = s;
        (*v).as.str.len = slen;
        return v;
    }
    if (c == '{') {
        (*p).depth = (*p).depth + 1u;
        VexJsonVal *obj = vex_json_parse_object(p);
        (*p).depth = (*p).depth - 1u;
        return obj;
    }
    if (c == '[') {
        (*p).depth = (*p).depth + 1u;
        VexJsonVal *arr = vex_json_parse_array(p);
        (*p).depth = (*p).depth - 1u;
        return arr;
    }
    if (c == 't' && (*p).pos + 4u <= (*p).len && memcmp((*p).src + (*p).pos, "true", 4u) == 0) {
        (*p).pos = (*p).pos + 4u;
        VexJsonVal *v = (VexJsonVal *) vex_json_alloc((*p).arena, sizeof(VexJsonVal));
        if (!v) {
            return nullptr;
        }
        (*v).kind = VEX_JSON_BOOL;
        (*v).as.boolVal = true;
        return v;
    }
    if (c == 'f' && (*p).pos + 5u <= (*p).len && memcmp((*p).src + (*p).pos, "false", 5u) == 0) {
        (*p).pos = (*p).pos + 5u;
        VexJsonVal *v = (VexJsonVal *) vex_json_alloc((*p).arena, sizeof(VexJsonVal));
        if (!v) {
            return nullptr;
        }
        (*v).kind = VEX_JSON_BOOL;
        (*v).as.boolVal = false;
        return v;
    }
    if (c == 'n' && (*p).pos + 4u <= (*p).len && memcmp((*p).src + (*p).pos, "null", 4u) == 0) {
        (*p).pos = (*p).pos + 4u;
        VexJsonVal *v = (VexJsonVal *) vex_json_alloc((*p).arena, sizeof(VexJsonVal));
        if (!v) {
            return nullptr;
        }
        (*v).kind = VEX_JSON_NULL;
        return v;
    }
    if (c == '-' || isdigit((unsigned char) c)) {
        return vex_json_parse_number(p);
    }
    return nullptr;
}

VexJsonVal *vex_json_parse(VexJsonArena *arena, const char *src, size_t len)
{
    if (!arena || !src) {
        return nullptr;
    }
    VexJsonParser p;
    p.arena = arena;
    p.src = src;
    p.len = len;
    p.pos = 0u;
    p.depth = 0u;
    return vex_json_parse_val(&p);
}

const VexJsonVal *vex_json_obj_get(const VexJsonVal *obj, const char *key)
{
    if (!obj || (*obj).kind != VEX_JSON_OBJECT || !key) {
        return nullptr;
    }
    for (size_t i = 0u; i < (*obj).as.obj.count; i++) {
        if (strcmp((*obj).as.obj.pairs[i].key, key) == 0) {
            return (*obj).as.obj.pairs[i].val;
        }
    }
    return nullptr;
}

const char *vex_json_as_str(const VexJsonVal *val, const char *fallback)
{
    if (!val || (*val).kind != VEX_JSON_STRING) {
        return fallback;
    }
    return (*val).as.str.data;
}

int64_t vex_json_as_int(const VexJsonVal *val, int64_t fallback)
{
    if (!val) {
        return fallback;
    }
    if ((*val).kind == VEX_JSON_INT) {
        return (*val).as.intVal;
    }
    if ((*val).kind == VEX_JSON_DOUBLE) {
        return (int64_t) (*val).as.doubleVal;
    }
    return fallback;
}

bool vex_jbuf_init(VexJsonBuf *buf)
{
    if (!buf) {
        return false;
    }
    (*buf).cap = 1024u;
    (*buf).len = 0u;
    (*buf).data = (char *) malloc((*buf).cap);
    if (!(*buf).data) {
        (*buf).cap = 0u;
        return false;
    }
    (*buf).data[0] = '\0';
    return true;
}

void vex_jbuf_free(VexJsonBuf *buf)
{
    if (!buf) {
        return;
    }
    free((*buf).data);
    (*buf).data = nullptr;
    (*buf).len = 0u;
    (*buf).cap = 0u;
}

bool vex_jbuf_raw(VexJsonBuf *buf, const char *data, size_t len)
{
    if (!buf || (!data && len > 0u)) {
        return false;
    }
    if ((*buf).len + len + 1u > (*buf).cap) {
        size_t next = (*buf).cap > 0u ? (*buf).cap * 2u : 1024u;
        while (next < (*buf).len + len + 1u) {
            next = next * 2u;
        }
        char *grown = (char *) realloc((*buf).data, next);
        if (!grown) {
            return false;
        }
        (*buf).data = grown;
        (*buf).cap = next;
    }
    if (len > 0u) {
        memcpy((*buf).data + (*buf).len, data, len);
    }
    (*buf).len = (*buf).len + len;
    (*buf).data[(*buf).len] = '\0';
    return true;
}

bool vex_jbuf_cstr(VexJsonBuf *buf, const char *s)
{
    if (!s) {
        return true;
    }
    return vex_jbuf_raw(buf, s, strlen(s));
}

bool vex_jbuf_str(VexJsonBuf *buf, const char *s)
{
    if (!vex_jbuf_raw(buf, "\"", 1u)) {
        return false;
    }
    if (s) {
        for (size_t i = 0u; s[i] != '\0'; i++) {
            unsigned char c = (unsigned char) s[i];
            if (c == '"') {
                if (!vex_jbuf_raw(buf, "\\\"", 2u)) {
                    return false;
                }
            } else if (c == '\\') {
                if (!vex_jbuf_raw(buf, "\\\\", 2u)) {
                    return false;
                }
            } else if (c == '\b') {
                if (!vex_jbuf_raw(buf, "\\b", 2u)) {
                    return false;
                }
            } else if (c == '\f') {
                if (!vex_jbuf_raw(buf, "\\f", 2u)) {
                    return false;
                }
            } else if (c == '\n') {
                if (!vex_jbuf_raw(buf, "\\n", 2u)) {
                    return false;
                }
            } else if (c == '\r') {
                if (!vex_jbuf_raw(buf, "\\r", 2u)) {
                    return false;
                }
            } else if (c == '\t') {
                if (!vex_jbuf_raw(buf, "\\t", 2u)) {
                    return false;
                }
            } else if (c < 0x20u) {
                char esc[8];
                snprintf(esc, sizeof(esc), "\\u%04x", (unsigned int) c);
                if (!vex_jbuf_cstr(buf, esc)) {
                    return false;
                }
            } else {
                char ch = (char) c;
                if (!vex_jbuf_raw(buf, &ch, 1u)) {
                    return false;
                }
            }
        }
    }
    return vex_jbuf_raw(buf, "\"", 1u);
}

bool vex_jbuf_int(VexJsonBuf *buf, int64_t v)
{
    char tmp[32];
    snprintf(tmp, sizeof(tmp), "%lld", (long long) v);
    return vex_jbuf_cstr(buf, tmp);
}

bool vex_jbuf_id(VexJsonBuf *buf, const VexJsonVal *id)
{
    if (!id || (*id).kind == VEX_JSON_NULL) {
        return vex_jbuf_cstr(buf, "null");
    }
    if ((*id).kind == VEX_JSON_INT) {
        return vex_jbuf_int(buf, (*id).as.intVal);
    }
    if ((*id).kind == VEX_JSON_STRING) {
        return vex_jbuf_str(buf, (*id).as.str.data);
    }
    return vex_jbuf_cstr(buf, "null");
}

bool vex_lsp_read_message(FILE *in, char **outBuf, size_t *outLen)
{
    if (!in || !outBuf || !outLen) {
        return false;
    }
    *outBuf = nullptr;
    *outLen = 0u;

    size_t contentLen = 0u;
    bool hasLen = false;
    char line[512];

    while (fgets(line, (int) sizeof(line), in)) {
        if (strcmp(line, "\r\n") == 0 || strcmp(line, "\n") == 0) {
            break;
        }
        if (strncmp(line, "Content-Length:", 15u) == 0 ||
            strncmp(line, "content-length:", 15u) == 0) {
            const char *p = line + 15;
            while (*p == ' ' || *p == '\t') {
                p = p + 1;
            }
            contentLen = (size_t) strtoull(p, nullptr, 10);
            hasLen = true;
        }
    }

    if (!hasLen || contentLen == 0u || contentLen > (64u * 1024u * 1024u)) {
        return false;
    }

    char *buf = (char *) malloc(contentLen + 1u);
    if (!buf) {
        return false;
    }
    size_t got = fread(buf, 1u, contentLen, in);
    if (got != contentLen) {
        free(buf);
        return false;
    }
    buf[contentLen] = '\0';
    *outBuf = buf;
    *outLen = contentLen;
    return true;
}

bool vex_lsp_write_message(FILE *out, const char *data, size_t len)
{
    if (!out || !data) {
        return false;
    }
    if (fprintf(out, "Content-Length: %zu\r\n\r\n", len) < 0) {
        return false;
    }
    if (len > 0u && fwrite(data, 1u, len, out) != len) {
        return false;
    }
    return fflush(out) == 0;
}
