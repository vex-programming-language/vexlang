#include "lsp_server.h"
#include "lsp_json.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

static int vex_lsp_hex(char c)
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

static char *vex_lsp_strdup(const char *s)
{
    if (!s) {
        s = "";
    }
    size_t len = strlen(s);
    char *copy = (char *) malloc(len + 1u);
    if (!copy) {
        return nullptr;
    }
    memcpy(copy, s, len + 1u);
    return copy;
}

static char *vex_lsp_uri_to_path(const char *uri)
{
    if (!uri) {
        return vex_lsp_strdup("");
    }
    const char *src = uri;
    if (strncmp(src, "file://", 7u) == 0) {
        src = src + 7;
    }
    size_t len = strlen(src);
    char *out = (char *) malloc(len + 1u);
    if (!out) {
        return nullptr;
    }
    size_t j = 0u;
    for (size_t i = 0u; i < len; i++) {
        if (src[i] == '%' && i + 2u < len) {
            int hi = vex_lsp_hex(src[i + 1u]);
            int lo = vex_lsp_hex(src[i + 2u]);
            if (hi >= 0 && lo >= 0) {
                out[j] = (char) ((hi << 4) | lo);
                j = j + 1u;
                i = i + 2u;
                continue;
            }
        }
        out[j] = src[i];
        j = j + 1u;
    }
    out[j] = '\0';
    return out;
}

static char *vex_lsp_path_to_uri(const char *path)
{
    if (!path || path[0] == '\0') {
        return vex_lsp_strdup("");
    }
    if (strncmp(path, "file://", 7u) == 0) {
        return vex_lsp_strdup(path);
    }
    size_t len = strlen(path);
    char *out = (char *) malloc(len * 3u + 16u);
    if (!out) {
        return nullptr;
    }
    memcpy(out, "file://", 7u);
    size_t j = 7u;
    for (size_t i = 0u; i < len; i++) {
        unsigned char c = (unsigned char) path[i];
        if (c == ' ') {
            out[j] = '%';
            out[j + 1u] = '2';
            out[j + 2u] = '0';
            j = j + 3u;
        } else {
            out[j] = (char) c;
            j = j + 1u;
        }
    }
    out[j] = '\0';
    return out;
}

static bool vex_lsp_is_ident_char(char c)
{
    unsigned char u = (unsigned char) c;
    return isalnum(u) || c == '_';
}

static bool vex_lsp_add_stdlib_dir(VexLspServer *server, const char *dir)
{
    if (!server || !dir || dir[0] == '\0') {
        return false;
    }
    for (size_t i = 0u; i < (*server).stdlibCount; i++) {
        if (strcmp((*server).stdlibDirs[i], dir) == 0) {
            return true;
        }
    }
    char **grown = (char **) realloc((*server).stdlibDirs, ((*server).stdlibCount + 1u) * sizeof(char *));
    if (!grown) {
        return false;
    }
    (*server).stdlibDirs = grown;
    (*server).stdlibDirs[(*server).stdlibCount] = vex_lsp_strdup(dir);
    (*server).stdlibCount = (*server).stdlibCount + 1u;
    return true;
}

/**
 * Registers VEX_HOME and executable-relative stdlib roots (core + volatile).
 * @param server LSP server instance
 */
static void vex_lsp_detect_default_stdlibs(VexLspServer *server)
{
    const char *envHome = getenv("VEX_HOME");
    if (envHome && envHome[0] != '\0') {
        vex_lsp_add_stdlib_dir(server, envHome);
        char volBuf[PATH_MAX];
        snprintf(volBuf, sizeof(volBuf), "%s/volatile", envHome);
        if (access(volBuf, R_OK) == 0) {
            vex_lsp_add_stdlib_dir(server, volBuf);
        }
    }

    char raw[PATH_MAX];
    memset(raw, 0, sizeof(raw));
    bool hasExe = false;
#if defined(__APPLE__)
    uint32_t sz = (uint32_t) sizeof(raw);
    if (_NSGetExecutablePath(raw, &sz) == 0) {
        hasExe = true;
    }
#elif !defined(_WIN32)
    ssize_t n = readlink("/proc/self/exe", raw, sizeof(raw) - 1u);
    if (n > 0) {
        raw[n] = '\0';
        hasExe = true;
    }
#endif
    if (!hasExe) {
        return;
    }

    char dir[PATH_MAX];
    if (realpath(raw, dir) == nullptr) {
        snprintf(dir, sizeof(dir), "%s", raw);
    }
    for (size_t step = 0u; step < 6u; step++) {
        char *sl = strrchr(dir, '/');
        if (!sl) {
            break;
        }
        if (sl == dir) {
            dir[1] = '\0';
        } else {
            *sl = '\0';
        }
        char probeCore[PATH_MAX];
        snprintf(probeCore, sizeof(probeCore), "%s/core/lang/Console.vex", dir);
        if (access(probeCore, R_OK) == 0) {
            vex_lsp_add_stdlib_dir(server, dir);
            char volBuf[PATH_MAX];
            snprintf(volBuf, sizeof(volBuf), "%s/volatile", dir);
            if (access(volBuf, R_OK) == 0) {
                vex_lsp_add_stdlib_dir(server, volBuf);
            }
            break;
        }
        if (dir[0] == '/' && dir[1] == '\0') {
            break;
        }
    }
}

static void vex_lsp_doc_clear(VexLspDoc *doc)
{
    if (!doc) {
        return;
    }
    free((*doc).uri);
    free((*doc).path);
    free((*doc).text);
    if ((*doc).hasCurrent) {
        vex_front_analysis_free(&(*doc).current);
    }
    if ((*doc).hasLastGood) {
        vex_front_analysis_free(&(*doc).lastGood);
    }
    memset(doc, 0, sizeof(*doc));
}

static VexLspDoc *vex_lsp_find_doc(VexLspServer *server, const char *uri)
{
    if (!server || !uri) {
        return nullptr;
    }
    for (size_t i = 0u; i < (*server).docCount; i++) {
        if (strcmp((*server).docs[i].uri, uri) == 0) {
            return &(*server).docs[i];
        }
    }
    return nullptr;
}

static VexLspDoc *vex_lsp_upsert_doc(VexLspServer *server, const char *uri,
                                     const char *text, int64_t version)
{
    VexLspDoc *doc = vex_lsp_find_doc(server, uri);
    if (!doc) {
        if ((*server).docCount == (*server).docCap) {
            size_t next = (*server).docCap > 0u ? (*server).docCap * 2u : 8u;
            VexLspDoc *grown = (VexLspDoc *) realloc((*server).docs, next * sizeof(VexLspDoc));
            if (!grown) {
                return nullptr;
            }
            (*server).docs = grown;
            (*server).docCap = next;
        }
        doc = &(*server).docs[(*server).docCount];
        memset(doc, 0, sizeof(*doc));
        (*doc).uri = vex_lsp_strdup(uri);
        (*doc).path = vex_lsp_uri_to_path(uri);
        (*server).docCount = (*server).docCount + 1u;
    }

    free((*doc).text);
    (*doc).text = vex_lsp_strdup(text ? text : "");
    (*doc).textLen = (*doc).text ? strlen((*doc).text) : 0u;
    (*doc).version = version;

    VexFrontAnalysis fresh;
    memset(&fresh, 0, sizeof(fresh));
    const char *const *dirs = (const char *const *) (*server).stdlibDirs;
    if (vex_front_analyze_source((*doc).text, (*doc).textLen, (*doc).path,
                                 dirs, (*server).stdlibCount, &fresh)) {
        if ((*doc).hasCurrent) {
            vex_front_analysis_free(&(*doc).current);
        }
        (*doc).current = fresh;
        (*doc).hasCurrent = true;

        if (fresh.parseOk) {
            VexFrontAnalysis copy;
            memset(&copy, 0, sizeof(copy));
            if (vex_front_analyze_source((*doc).text, (*doc).textLen, (*doc).path,
                                         dirs, (*server).stdlibCount, &copy)) {
                if ((*doc).hasLastGood) {
                    vex_front_analysis_free(&(*doc).lastGood);
                }
                (*doc).lastGood = copy;
                (*doc).hasLastGood = true;
            }
        }
    }
    return doc;
}

static const VexFrontAnalysis *vex_lsp_active_analysis(const VexLspDoc *doc)
{
    if (!doc) {
        return nullptr;
    }
    if ((*doc).hasCurrent && (*doc).current.parseOk) {
        return &(*doc).current;
    }
    if ((*doc).hasLastGood) {
        return &(*doc).lastGood;
    }
    if ((*doc).hasCurrent) {
        return &(*doc).current;
    }
    return nullptr;
}

static bool vex_lsp_same_file(const char *diagFile, const char *docPath)
{
    if (!diagFile || diagFile[0] == '\0' || !docPath || docPath[0] == '\0') {
        return true;
    }
    if (strcmp(diagFile, docPath) == 0) {
        return true;
    }
    const char *s1 = strrchr(diagFile, '/');
    const char *s2 = strrchr(docPath, '/');
    const char *b1 = s1 ? s1 + 1 : diagFile;
    const char *b2 = s2 ? s2 + 1 : docPath;
    return strcmp(b1, b2) == 0;
}

static void vex_lsp_publish_diagnostics(FILE *out, const VexLspDoc *doc)
{
    VexJsonBuf jb;
    if (!vex_jbuf_init(&jb)) {
        return;
    }
    vex_jbuf_cstr(&jb, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":");
    vex_jbuf_str(&jb, (*doc).uri);
    vex_jbuf_cstr(&jb, ",\"diagnostics\":[");

    bool first = true;
    if ((*doc).hasCurrent) {
        for (size_t i = 0u; i < (*doc).current.diagCount; i++) {
            const VexFrontDiag *d = &(*doc).current.diags[i];
            if (!vex_lsp_same_file((*d).file, (*doc).path)) {
                continue;
            }
            if (!first) {
                vex_jbuf_cstr(&jb, ",");
            }
            first = false;
            int64_t line0 = (*d).line > 0u ? (int64_t) ((*d).line - 1u) : 0;
            int64_t col0 = (*d).col > 0u ? (int64_t) ((*d).col - 1u) : 0;
            int64_t sev = (int64_t) (*d).severity + 1;
            if (sev < 1 || sev > 4) {
                sev = 1;
            }
            vex_jbuf_cstr(&jb, "{\"range\":{\"start\":{\"line\":");
            vex_jbuf_int(&jb, line0);
            vex_jbuf_cstr(&jb, ",\"character\":");
            vex_jbuf_int(&jb, col0);
            vex_jbuf_cstr(&jb, "},\"end\":{\"line\":");
            vex_jbuf_int(&jb, line0);
            vex_jbuf_cstr(&jb, ",\"character\":");
            vex_jbuf_int(&jb, col0 + 1);
            vex_jbuf_cstr(&jb, "}},\"severity\":");
            vex_jbuf_int(&jb, sev);
            if ((*d).code && (*d).code[0] != '\0') {
                vex_jbuf_cstr(&jb, ",\"code\":");
                vex_jbuf_str(&jb, (*d).code);
            }
            vex_jbuf_cstr(&jb, ",\"source\":\"vexc\",\"message\":");
            vex_jbuf_str(&jb, (*d).message);
            vex_jbuf_cstr(&jb, "}");
        }
    }

    vex_jbuf_cstr(&jb, "]}}");
    vex_lsp_write_message(out, jb.data, jb.len);
    vex_jbuf_free(&jb);
}

static bool vex_lsp_get_line_slice(const char *text, size_t textLen, int64_t line0,
                                   const char **outStart, size_t *outLen)
{
    if (!text || line0 < 0) {
        return false;
    }
    int64_t curLine = 0;
    size_t pos = 0u;
    while (pos < textLen && curLine < line0) {
        if (text[pos] == '\n') {
            curLine = curLine + 1;
        }
        pos = pos + 1u;
    }
    if (curLine != line0) {
        return false;
    }
    size_t start = pos;
    while (pos < textLen && text[pos] != '\n' && text[pos] != '\r') {
        pos = pos + 1u;
    }
    *outStart = text + start;
    *outLen = pos - start;
    return true;
}

static void vex_lsp_word_at(const char *line, size_t lineLen, int64_t col0,
                            char *outWord, size_t wordCap,
                            char *outReceiver, size_t recvCap,
                            bool *outAfterHash)
{
    outWord[0] = '\0';
    outReceiver[0] = '\0';
    if (outAfterHash) {
        *outAfterHash = false;
    }
    if (!line || col0 < 0) {
        return;
    }
    size_t c = (size_t) col0;
    if (c > lineLen) {
        c = lineLen;
    }
    size_t start = c;
    while (start > 0u && vex_lsp_is_ident_char(line[start - 1u])) {
        start = start - 1u;
    }
    size_t end = c;
    while (end < lineLen && vex_lsp_is_ident_char(line[end])) {
        end = end + 1u;
    }
    size_t wlen = end - start;
    if (wlen >= wordCap) {
        wlen = wordCap - 1u;
    }
    if (wlen > 0u) {
        memcpy(outWord, line + start, wlen);
    }
    outWord[wlen] = '\0';

    if (start > 0u && line[start - 1u] == '#') {
        if (outAfterHash) {
            *outAfterHash = true;
        }
        return;
    }

    if (start > 0u && line[start - 1u] == '.') {
        size_t rEnd = start - 1u;
        size_t rStart = rEnd;
        while (rStart > 0u && vex_lsp_is_ident_char(line[rStart - 1u])) {
            rStart = rStart - 1u;
        }
        size_t rlen = rEnd - rStart;
        if (rlen >= recvCap) {
            rlen = recvCap - 1u;
        }
        if (rlen > 0u) {
            memcpy(outReceiver, line + rStart, rlen);
        }
        outReceiver[rlen] = '\0';
    }
}

static const char *vex_lsp_resolve_var_type(const VexFrontAnalysis *an,
                                            const char *name, uint32_t line1)
{
    if (!an || !name || name[0] == '\0') {
        return nullptr;
    }
    if (strcmp(name, "self") == 0) {
        return (*an).primaryClass;
    }
    for (size_t i = 0u; i < (*an).symbolCount; i++) {
        const VexFrontSymbol *s = &(*an).symbols[i];
        if (!(*s).isPrimaryFile) {
            continue;
        }
        if (((*s).kind == VEX_FSYM_LOCAL || (*s).kind == VEX_FSYM_PARAM) &&
            strcmp((*s).name, name) == 0 &&
            line1 >= (*s).scopeStartLine && line1 <= (*s).scopeEndLine) {
            return (*s).typeName;
        }
    }
    for (size_t i = 0u; i < (*an).symbolCount; i++) {
        const VexFrontSymbol *s = &(*an).symbols[i];
        if ((*s).isPrimaryFile &&
            ((*s).kind == VEX_FSYM_FIELD || (*s).kind == VEX_FSYM_MOD_VAR) &&
            strcmp((*s).name, name) == 0) {
            return (*s).typeName;
        }
    }
    for (size_t i = 0u; i < (*an).symbolCount; i++) {
        const VexFrontSymbol *s = &(*an).symbols[i];
        if (((*s).kind == VEX_FSYM_CLASS || (*s).kind == VEX_FSYM_ENUM) &&
            strcmp((*s).name, name) == 0) {
            return (*s).name;
        }
    }
    return nullptr;
}

static void vex_lsp_strip_slice_suffix(const char *typeName, char *out, size_t cap)
{
    if (!typeName) {
        out[0] = '\0';
        return;
    }
    size_t len = strlen(typeName);
    if (len >= 2u && typeName[len - 2u] == '[' && typeName[len - 1u] == ']') {
        len = len - 2u;
    }
    if (len >= cap) {
        len = cap - 1u;
    }
    memcpy(out, typeName, len);
    out[len] = '\0';
}

static const VexFrontSymbol *vex_lsp_find_symbol(const VexFrontAnalysis *an,
                                                 const char *word,
                                                 const char *receiver,
                                                 uint32_t line1)
{
    if (!an || !word || word[0] == '\0') {
        return nullptr;
    }

    if (receiver && receiver[0] != '\0') {
        const char *recvType = vex_lsp_resolve_var_type(an, receiver, line1);
        char baseType[256];
        vex_lsp_strip_slice_suffix(recvType ? recvType : receiver, baseType, sizeof(baseType));
        for (size_t i = 0u; i < (*an).symbolCount; i++) {
            const VexFrontSymbol *s = &(*an).symbols[i];
            if (strcmp((*s).owner, baseType) == 0 && strcmp((*s).name, word) == 0) {
                return s;
            }
        }
    }

    for (size_t i = 0u; i < (*an).symbolCount; i++) {
        const VexFrontSymbol *s = &(*an).symbols[i];
        if ((*s).isPrimaryFile &&
            ((*s).kind == VEX_FSYM_LOCAL || (*s).kind == VEX_FSYM_PARAM) &&
            strcmp((*s).name, word) == 0 &&
            line1 >= (*s).scopeStartLine && line1 <= (*s).scopeEndLine) {
            return s;
        }
    }

    for (size_t i = 0u; i < (*an).symbolCount; i++) {
        const VexFrontSymbol *s = &(*an).symbols[i];
        if ((*s).isPrimaryFile && strcmp((*s).name, word) == 0) {
            return s;
        }
    }

    for (size_t i = 0u; i < (*an).symbolCount; i++) {
        const VexFrontSymbol *s = &(*an).symbols[i];
        if (strcmp((*s).name, word) == 0) {
            return s;
        }
    }

    return nullptr;
}

static int vex_lsp_sym_kind(uint8_t k)
{
    if (k == VEX_FSYM_CLASS) {
        return 5;
    }
    if (k == VEX_FSYM_FIELD) {
        return 8;
    }
    if (k == VEX_FSYM_METHOD) {
        return 6;
    }
    if (k == VEX_FSYM_CONSTRUCTOR) {
        return 9;
    }
    if (k == VEX_FSYM_ENUM) {
        return 10;
    }
    if (k == VEX_FSYM_ENUM_MEMBER) {
        return 22;
    }
    if (k == VEX_FSYM_MOD_VAR) {
        return 13;
    }
    if (k == VEX_FSYM_ANNOTATION) {
        return 14;
    }
    return 13;
}

static int vex_lsp_comp_kind(uint8_t k)
{
    if (k == VEX_FSYM_CLASS) {
        return 7;
    }
    if (k == VEX_FSYM_FIELD) {
        return 5;
    }
    if (k == VEX_FSYM_METHOD) {
        return 2;
    }
    if (k == VEX_FSYM_CONSTRUCTOR) {
        return 4;
    }
    if (k == VEX_FSYM_ENUM) {
        return 13;
    }
    if (k == VEX_FSYM_ENUM_MEMBER) {
        return 20;
    }
    if (k == VEX_FSYM_ANNOTATION) {
        return 14;
    }
    return 6;
}

static void vex_lsp_send_result(FILE *out, const VexJsonVal *id, const char *resultJson)
{
    VexJsonBuf jb;
    if (!vex_jbuf_init(&jb)) {
        return;
    }
    vex_jbuf_cstr(&jb, "{\"jsonrpc\":\"2.0\",\"id\":");
    vex_jbuf_id(&jb, id);
    vex_jbuf_cstr(&jb, ",\"result\":");
    vex_jbuf_cstr(&jb, resultJson ? resultJson : "null");
    vex_jbuf_cstr(&jb, "}");
    vex_lsp_write_message(out, jb.data, jb.len);
    vex_jbuf_free(&jb);
}

static void vex_lsp_handle_initialize(VexLspServer *server, FILE *out,
                                      const VexJsonVal *id, const VexJsonVal *params)
{
    const char *rootUri = vex_json_as_str(vex_json_obj_get(params, "rootUri"), nullptr);
    const char *rootPath = vex_json_as_str(vex_json_obj_get(params, "rootPath"), nullptr);
    if (rootUri && rootUri[0] != '\0') {
        char *decoded = vex_lsp_uri_to_path(rootUri);
        if (decoded) {
            vex_lsp_add_stdlib_dir(server, decoded);
            free(decoded);
        }
    } else if (rootPath && rootPath[0] != '\0') {
        vex_lsp_add_stdlib_dir(server, rootPath);
    }
    const VexJsonVal *folders = vex_json_obj_get(params, "workspaceFolders");
    if (folders && (*folders).kind == VEX_JSON_ARRAY) {
        for (size_t i = 0u; i < (*folders).as.arr.count; i++) {
            const char *furi = vex_json_as_str(vex_json_obj_get((*folders).as.arr.items[i], "uri"), nullptr);
            if (furi && furi[0] != '\0') {
                char *decoded = vex_lsp_uri_to_path(furi);
                if (decoded) {
                    vex_lsp_add_stdlib_dir(server, decoded);
                    free(decoded);
                }
            }
        }
    }
    (*server).initialized = true;

    const char *caps =
        "{\"capabilities\":{"
        "\"textDocumentSync\":1,"
        "\"hoverProvider\":true,"
        "\"definitionProvider\":true,"
        "\"documentSymbolProvider\":true,"
        "\"completionProvider\":{\"triggerCharacters\":[\".\",\"#\"]},"
        "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\"]}"
        "},\"serverInfo\":{\"name\":\"vex-lsp\",\"version\":\"0.1.0\"}}";
    vex_lsp_send_result(out, id, caps);
}

static void vex_lsp_handle_document_symbol(VexLspServer *server, FILE *out,
                                           const VexJsonVal *id, const VexJsonVal *params)
{
    const VexJsonVal *td = vex_json_obj_get(params, "textDocument");
    const char *uri = vex_json_as_str(vex_json_obj_get(td, "uri"), "");
    const VexLspDoc *doc = vex_lsp_find_doc(server, uri);
    const VexFrontAnalysis *an = vex_lsp_active_analysis(doc);
    if (!an) {
        vex_lsp_send_result(out, id, "[]");
        return;
    }

    VexJsonBuf jb;
    if (!vex_jbuf_init(&jb)) {
        return;
    }
    vex_jbuf_cstr(&jb, "[");
    bool first = true;
    for (size_t i = 0u; i < (*an).symbolCount; i++) {
        const VexFrontSymbol *s = &(*an).symbols[i];
        if (!(*s).isPrimaryFile) {
            continue;
        }
        if ((*s).kind == VEX_FSYM_LOCAL || (*s).kind == VEX_FSYM_PARAM) {
            continue;
        }
        if (!first) {
            vex_jbuf_cstr(&jb, ",");
        }
        first = false;
        int64_t line0 = (*s).line > 0u ? (int64_t) ((*s).line - 1u) : 0;
        vex_jbuf_cstr(&jb, "{\"name\":");
        vex_jbuf_str(&jb, (*s).name);
        vex_jbuf_cstr(&jb, ",\"detail\":");
        vex_jbuf_str(&jb, (*s).signature);
        vex_jbuf_cstr(&jb, ",\"kind\":");
        vex_jbuf_int(&jb, vex_lsp_sym_kind((*s).kind));
        vex_jbuf_cstr(&jb, ",\"range\":{\"start\":{\"line\":");
        vex_jbuf_int(&jb, line0);
        vex_jbuf_cstr(&jb, ",\"character\":0},\"end\":{\"line\":");
        vex_jbuf_int(&jb, line0);
        vex_jbuf_cstr(&jb, ",\"character\":80}},\"selectionRange\":{\"start\":{\"line\":");
        vex_jbuf_int(&jb, line0);
        vex_jbuf_cstr(&jb, ",\"character\":0},\"end\":{\"line\":");
        vex_jbuf_int(&jb, line0);
        vex_jbuf_cstr(&jb, ",\"character\":80}}}");
    }
    vex_jbuf_cstr(&jb, "]");
    vex_lsp_send_result(out, id, jb.data);
    vex_jbuf_free(&jb);
}

static void vex_lsp_handle_hover(VexLspServer *server, FILE *out,
                                 const VexJsonVal *id, const VexJsonVal *params)
{
    const VexJsonVal *td = vex_json_obj_get(params, "textDocument");
    const VexJsonVal *pos = vex_json_obj_get(params, "position");
    const char *uri = vex_json_as_str(vex_json_obj_get(td, "uri"), "");
    int64_t line0 = vex_json_as_int(vex_json_obj_get(pos, "line"), -1);
    int64_t col0 = vex_json_as_int(vex_json_obj_get(pos, "character"), -1);

    const VexLspDoc *doc = vex_lsp_find_doc(server, uri);
    const VexFrontAnalysis *an = vex_lsp_active_analysis(doc);
    if (!doc || !an || line0 < 0 || col0 < 0) {
        vex_lsp_send_result(out, id, "null");
        return;
    }

    const char *lineStr = nullptr;
    size_t lineLen = 0u;
    if (!vex_lsp_get_line_slice((*doc).text, (*doc).textLen, line0, &lineStr, &lineLen)) {
        vex_lsp_send_result(out, id, "null");
        return;
    }

    char word[128];
    char receiver[128];
    bool afterHash = false;
    vex_lsp_word_at(lineStr, lineLen, col0, word, sizeof(word), receiver, sizeof(receiver), &afterHash);
    if (word[0] == '\0') {
        vex_lsp_send_result(out, id, "null");
        return;
    }

    uint32_t line1 = (uint32_t) (line0 + 1);
    const VexFrontSymbol *sym = vex_lsp_find_symbol(an, word, receiver, line1);
    if (sym) {
        VexJsonBuf md;
        if (!vex_jbuf_init(&md)) {
            return;
        }
        vex_jbuf_cstr(&md, "```vex\n");
        if ((*sym).owner && (*sym).owner[0] != '\0' && (*sym).kind != VEX_FSYM_LOCAL && (*sym).kind != VEX_FSYM_PARAM) {
            vex_jbuf_cstr(&md, (*sym).owner);
            vex_jbuf_cstr(&md, ".");
        }
        vex_jbuf_cstr(&md, (*sym).signature);
        vex_jbuf_cstr(&md, "\n```");
        if ((*sym).doc && (*sym).doc[0] != '\0') {
            vex_jbuf_cstr(&md, "\n\n");
            vex_jbuf_cstr(&md, (*sym).doc);
        }

        VexJsonBuf res;
        if (!vex_jbuf_init(&res)) {
            vex_jbuf_free(&md);
            return;
        }
        vex_jbuf_cstr(&res, "{\"contents\":{\"kind\":\"markdown\",\"value\":");
        vex_jbuf_str(&res, md.data);
        vex_jbuf_cstr(&res, "}}");
        vex_lsp_send_result(out, id, res.data);
        vex_jbuf_free(&res);
        vex_jbuf_free(&md);
        return;
    }

    for (size_t i = 0u; i < (*an).exprCount; i++) {
        const VexFrontExprInfo *ex = &(*an).exprs[i];
        if ((*ex).line == line1 && (*ex).col > 0u &&
            (int64_t) ((*ex).col - 1u) <= col0 &&
            col0 <= (int64_t) ((*ex).col + strlen(word))) {
            char buf[256];
            snprintf(buf, sizeof(buf), "```vex\n%s%s\n```",
                     (*ex).typeName, (*ex).isSlice ? "[]" : "");
            VexJsonBuf res;
            if (!vex_jbuf_init(&res)) {
                return;
            }
            vex_jbuf_cstr(&res, "{\"contents\":{\"kind\":\"markdown\",\"value\":");
            vex_jbuf_str(&res, buf);
            vex_jbuf_cstr(&res, "}}");
            vex_lsp_send_result(out, id, res.data);
            vex_jbuf_free(&res);
            return;
        }
    }

    vex_lsp_send_result(out, id, "null");
}

static void vex_lsp_send_location(FILE *out, const VexJsonVal *id,
                                  const char *filePath, uint32_t line1)
{
    if (!filePath || filePath[0] == '\0') {
        vex_lsp_send_result(out, id, "null");
        return;
    }
    char *targetUri = vex_lsp_path_to_uri(filePath);
    if (!targetUri) {
        vex_lsp_send_result(out, id, "null");
        return;
    }
    int64_t line0 = line1 > 0u ? (int64_t) (line1 - 1u) : 0;
    VexJsonBuf jb;
    if (!vex_jbuf_init(&jb)) {
        free(targetUri);
        return;
    }
    vex_jbuf_cstr(&jb, "{\"uri\":");
    vex_jbuf_str(&jb, targetUri);
    vex_jbuf_cstr(&jb, ",\"range\":{\"start\":{\"line\":");
    vex_jbuf_int(&jb, line0);
    vex_jbuf_cstr(&jb, ",\"character\":0},\"end\":{\"line\":");
    vex_jbuf_int(&jb, line0);
    vex_jbuf_cstr(&jb, ",\"character\":0}}}");
    vex_lsp_send_result(out, id, jb.data);
    vex_jbuf_free(&jb);
    free(targetUri);
}

static void vex_lsp_handle_definition(VexLspServer *server, FILE *out,
                                      const VexJsonVal *id, const VexJsonVal *params)
{
    const VexJsonVal *td = vex_json_obj_get(params, "textDocument");
    const VexJsonVal *pos = vex_json_obj_get(params, "position");
    const char *uri = vex_json_as_str(vex_json_obj_get(td, "uri"), "");
    int64_t line0 = vex_json_as_int(vex_json_obj_get(pos, "line"), -1);
    int64_t col0 = vex_json_as_int(vex_json_obj_get(pos, "character"), -1);

    const VexLspDoc *doc = vex_lsp_find_doc(server, uri);
    const VexFrontAnalysis *an = vex_lsp_active_analysis(doc);
    if (!doc || !an || line0 < 0 || col0 < 0) {
        vex_lsp_send_result(out, id, "null");
        return;
    }

    uint32_t line1 = (uint32_t) (line0 + 1);
    for (size_t i = 0u; i < (*an).importCount; i++) {
        if ((*an).imports[i].line == line1 && (*an).imports[i].resolvedFile[0] != '\0') {
            vex_lsp_send_location(out, id, (*an).imports[i].resolvedFile, 1u);
            return;
        }
    }

    const char *lineStr = nullptr;
    size_t lineLen = 0u;
    if (!vex_lsp_get_line_slice((*doc).text, (*doc).textLen, line0, &lineStr, &lineLen)) {
        vex_lsp_send_result(out, id, "null");
        return;
    }

    char word[128];
    char receiver[128];
    bool afterHash = false;
    vex_lsp_word_at(lineStr, lineLen, col0, word, sizeof(word), receiver, sizeof(receiver), &afterHash);
    if (word[0] == '\0') {
        vex_lsp_send_result(out, id, "null");
        return;
    }

    const VexFrontSymbol *sym = vex_lsp_find_symbol(an, word, receiver, line1);
    if (sym && (*sym).file && (*sym).file[0] != '\0') {
        vex_lsp_send_location(out, id, (*sym).file, (*sym).line);
        return;
    }

    for (size_t i = 0u; i < (*an).exprCount; i++) {
        const VexFrontExprInfo *ex = &(*an).exprs[i];
        if ((*ex).line == line1 && (*ex).defFile[0] != '\0' && (*ex).defLine > 0u) {
            vex_lsp_send_location(out, id, (*ex).defFile, (*ex).defLine);
            return;
        }
    }

    vex_lsp_send_result(out, id, "null");
}

static bool vex_lsp_prefix_match(const char *candidate, const char *prefix)
{
    if (!prefix || prefix[0] == '\0') {
        return true;
    }
    if (!candidate) {
        return false;
    }
    size_t plen = strlen(prefix);
    for (size_t i = 0u; i < plen; i++) {
        if (tolower((unsigned char) candidate[i]) != tolower((unsigned char) prefix[i])) {
            return false;
        }
    }
    return true;
}

static void vex_lsp_append_comp_item(VexJsonBuf *jb, bool *first,
                                     const char *label, int kind,
                                     const char *detail, const char *doc)
{
    if (!*first) {
        vex_jbuf_cstr(jb, ",");
    }
    *first = false;
    vex_jbuf_cstr(jb, "{\"label\":");
    vex_jbuf_str(jb, label);
    vex_jbuf_cstr(jb, ",\"kind\":");
    vex_jbuf_int(jb, kind);
    if (detail && detail[0] != '\0') {
        vex_jbuf_cstr(jb, ",\"detail\":");
        vex_jbuf_str(jb, detail);
    }
    if (doc && doc[0] != '\0') {
        vex_jbuf_cstr(jb, ",\"documentation\":");
        vex_jbuf_str(jb, doc);
    }
    vex_jbuf_cstr(jb, "}");
}

static void vex_lsp_handle_completion(VexLspServer *server, FILE *out,
                                      const VexJsonVal *id, const VexJsonVal *params)
{
    const VexJsonVal *td = vex_json_obj_get(params, "textDocument");
    const VexJsonVal *pos = vex_json_obj_get(params, "position");
    const char *uri = vex_json_as_str(vex_json_obj_get(td, "uri"), "");
    int64_t line0 = vex_json_as_int(vex_json_obj_get(pos, "line"), -1);
    int64_t col0 = vex_json_as_int(vex_json_obj_get(pos, "character"), -1);

    const VexLspDoc *doc = vex_lsp_find_doc(server, uri);
    const VexFrontAnalysis *an = vex_lsp_active_analysis(doc);
    if (!doc || line0 < 0 || col0 < 0) {
        vex_lsp_send_result(out, id, "[]");
        return;
    }

    const char *lineStr = nullptr;
    size_t lineLen = 0u;
    if (!vex_lsp_get_line_slice((*doc).text, (*doc).textLen, line0, &lineStr, &lineLen)) {
        vex_lsp_send_result(out, id, "[]");
        return;
    }

    char word[128];
    char receiver[128];
    bool afterHash = false;
    vex_lsp_word_at(lineStr, lineLen, col0, word, sizeof(word), receiver, sizeof(receiver), &afterHash);

    VexJsonBuf jb;
    if (!vex_jbuf_init(&jb)) {
        return;
    }
    vex_jbuf_cstr(&jb, "[");
    bool first = true;
    uint32_t line1 = (uint32_t) (line0 + 1);

    if (afterHash) {
        static const char *const directives[] = {
            "import", "package", "abstract", "final", "private", "internal",
            "override", "getter", "setter", "hotcode", "discrete", "notnull",
            "nonzero", "bounded", "primitive", "scalar", "closeable", "extern",
            "implements", "interface", "intention", "handle", "export", "intrinsic"
        };
        size_t dcount = sizeof(directives) / sizeof(directives[0]);
        for (size_t i = 0u; i < dcount; i++) {
            if (vex_lsp_prefix_match(directives[i], word)) {
                vex_lsp_append_comp_item(&jb, &first, directives[i], 14, "vex annotation", "");
            }
        }
        if (an) {
            for (size_t i = 0u; i < (*an).symbolCount; i++) {
                const VexFrontSymbol *s = &(*an).symbols[i];
                if ((*s).kind == VEX_FSYM_ANNOTATION && vex_lsp_prefix_match((*s).name, word)) {
                    vex_lsp_append_comp_item(&jb, &first, (*s).name, 14, (*s).signature, (*s).doc);
                }
            }
        }
        vex_jbuf_cstr(&jb, "]");
        vex_lsp_send_result(out, id, jb.data);
        vex_jbuf_free(&jb);
        return;
    }

    if (receiver[0] != '\0' && an) {
        const char *recvType = vex_lsp_resolve_var_type(an, receiver, line1);
        char baseType[256];
        vex_lsp_strip_slice_suffix(recvType ? recvType : receiver, baseType, sizeof(baseType));
        for (size_t i = 0u; i < (*an).symbolCount; i++) {
            const VexFrontSymbol *s = &(*an).symbols[i];
            if (strcmp((*s).owner, baseType) != 0) {
                continue;
            }
            if ((*s).kind == VEX_FSYM_LOCAL || (*s).kind == VEX_FSYM_PARAM ||
                (*s).kind == VEX_FSYM_CONSTRUCTOR) {
                continue;
            }
            if (vex_lsp_prefix_match((*s).name, word)) {
                vex_lsp_append_comp_item(&jb, &first, (*s).name,
                                         vex_lsp_comp_kind((*s).kind), (*s).signature, (*s).doc);
            }
        }
        vex_jbuf_cstr(&jb, "]");
        vex_lsp_send_result(out, id, jb.data);
        vex_jbuf_free(&jb);
        return;
    }

    if (an) {
        for (size_t i = 0u; i < (*an).symbolCount; i++) {
            const VexFrontSymbol *s = &(*an).symbols[i];
            if ((*s).kind == VEX_FSYM_LOCAL || (*s).kind == VEX_FSYM_PARAM) {
                if (!(*s).isPrimaryFile || line1 < (*s).scopeStartLine || line1 > (*s).scopeEndLine) {
                    continue;
                }
            } else if ((*s).kind != VEX_FSYM_CLASS && (*s).kind != VEX_FSYM_ENUM && !(*s).isPrimaryFile) {
                continue;
            }
            if (vex_lsp_prefix_match((*s).name, word)) {
                vex_lsp_append_comp_item(&jb, &first, (*s).name,
                                         vex_lsp_comp_kind((*s).kind), (*s).signature, (*s).doc);
            }
        }
    }

    static const char *const keywords[] = {
        "class", "struct", "construct", "deconstruct", "enum", "fn",
        "if", "else", "while", "for", "switch", "case", "default",
        "break", "continue", "return", "self", "true", "false", "null",
        "u8", "u16", "u32", "u64", "i8", "i16", "i32", "i64",
        "f32", "f64", "bool", "string", "utf8", "bytes", "any"
    };
    size_t kcount = sizeof(keywords) / sizeof(keywords[0]);
    for (size_t i = 0u; i < kcount; i++) {
        if (vex_lsp_prefix_match(keywords[i], word)) {
            vex_lsp_append_comp_item(&jb, &first, keywords[i], 14, "vex keyword/type", "");
        }
    }

    vex_jbuf_cstr(&jb, "]");
    vex_lsp_send_result(out, id, jb.data);
    vex_jbuf_free(&jb);
}

static void vex_lsp_handle_signature_help(VexLspServer *server, FILE *out,
                                          const VexJsonVal *id, const VexJsonVal *params)
{
    const VexJsonVal *td = vex_json_obj_get(params, "textDocument");
    const VexJsonVal *pos = vex_json_obj_get(params, "position");
    const char *uri = vex_json_as_str(vex_json_obj_get(td, "uri"), "");
    int64_t line0 = vex_json_as_int(vex_json_obj_get(pos, "line"), -1);
    int64_t col0 = vex_json_as_int(vex_json_obj_get(pos, "character"), -1);

    const VexLspDoc *doc = vex_lsp_find_doc(server, uri);
    const VexFrontAnalysis *an = vex_lsp_active_analysis(doc);
    if (!doc || !an || line0 < 0 || col0 < 0) {
        vex_lsp_send_result(out, id, "null");
        return;
    }

    const char *lineStr = nullptr;
    size_t lineLen = 0u;
    if (!vex_lsp_get_line_slice((*doc).text, (*doc).textLen, line0, &lineStr, &lineLen)) {
        vex_lsp_send_result(out, id, "null");
        return;
    }

    size_t c = (size_t) col0;
    if (c > lineLen) {
        c = lineLen;
    }
    int depth = 0;
    int64_t activeParam = 0;
    size_t openPos = lineLen + 1u;
    for (size_t i = c; i > 0u; i--) {
        char ch = lineStr[i - 1u];
        if (ch == ')') {
            depth = depth + 1;
        } else if (ch == '(') {
            if (depth == 0) {
                openPos = i - 1u;
                break;
            }
            depth = depth - 1;
        } else if (ch == ',' && depth == 0) {
            activeParam = activeParam + 1;
        }
    }
    if (openPos > lineLen || openPos == 0u) {
        vex_lsp_send_result(out, id, "null");
        return;
    }

    char callee[128];
    char receiver[128];
    vex_lsp_word_at(lineStr, lineLen, (int64_t) openPos, callee, sizeof(callee),
                    receiver, sizeof(receiver), nullptr);
    if (callee[0] == '\0') {
        vex_lsp_send_result(out, id, "null");
        return;
    }

    uint32_t line1 = (uint32_t) (line0 + 1);
    const VexFrontSymbol *sym = vex_lsp_find_symbol(an, callee, receiver, line1);
    if (!sym || ((*sym).kind != VEX_FSYM_METHOD && (*sym).kind != VEX_FSYM_CONSTRUCTOR)) {
        vex_lsp_send_result(out, id, "null");
        return;
    }

    VexJsonBuf jb;
    if (!vex_jbuf_init(&jb)) {
        return;
    }
    vex_jbuf_cstr(&jb, "{\"signatures\":[{\"label\":");
    vex_jbuf_str(&jb, (*sym).signature);
    if ((*sym).doc && (*sym).doc[0] != '\0') {
        vex_jbuf_cstr(&jb, ",\"documentation\":");
        vex_jbuf_str(&jb, (*sym).doc);
    }
    vex_jbuf_cstr(&jb, "}],\"activeSignature\":0,\"activeParameter\":");
    vex_jbuf_int(&jb, activeParam);
    vex_jbuf_cstr(&jb, "}");
    vex_lsp_send_result(out, id, jb.data);
    vex_jbuf_free(&jb);
}

static void vex_lsp_handle_did_open(VexLspServer *server, FILE *out, const VexJsonVal *params)
{
    const VexJsonVal *td = vex_json_obj_get(params, "textDocument");
    const char *uri = vex_json_as_str(vex_json_obj_get(td, "uri"), nullptr);
    const char *text = vex_json_as_str(vex_json_obj_get(td, "text"), "");
    int64_t version = vex_json_as_int(vex_json_obj_get(td, "version"), 0);
    if (!uri) {
        return;
    }
    VexLspDoc *doc = vex_lsp_upsert_doc(server, uri, text, version);
    if (doc) {
        vex_lsp_publish_diagnostics(out, doc);
    }
}

static void vex_lsp_handle_did_change(VexLspServer *server, FILE *out, const VexJsonVal *params)
{
    const VexJsonVal *td = vex_json_obj_get(params, "textDocument");
    const char *uri = vex_json_as_str(vex_json_obj_get(td, "uri"), nullptr);
    int64_t version = vex_json_as_int(vex_json_obj_get(td, "version"), 0);
    const VexJsonVal *changes = vex_json_obj_get(params, "contentChanges");
    if (!uri || !changes || (*changes).kind != VEX_JSON_ARRAY || (*changes).as.arr.count == 0u) {
        return;
    }
    const VexJsonVal *last = (*changes).as.arr.items[(*changes).as.arr.count - 1u];
    const char *text = vex_json_as_str(vex_json_obj_get(last, "text"), nullptr);
    if (!text) {
        return;
    }
    VexLspDoc *doc = vex_lsp_upsert_doc(server, uri, text, version);
    if (doc) {
        vex_lsp_publish_diagnostics(out, doc);
    }
}

static void vex_lsp_handle_did_close(VexLspServer *server, FILE *out, const VexJsonVal *params)
{
    const VexJsonVal *td = vex_json_obj_get(params, "textDocument");
    const char *uri = vex_json_as_str(vex_json_obj_get(td, "uri"), nullptr);
    if (!uri) {
        return;
    }
    VexJsonBuf jb;
    if (vex_jbuf_init(&jb)) {
        vex_jbuf_cstr(&jb, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":");
        vex_jbuf_str(&jb, uri);
        vex_jbuf_cstr(&jb, ",\"diagnostics\":[]}}");
        vex_lsp_write_message(out, jb.data, jb.len);
        vex_jbuf_free(&jb);
    }
    for (size_t i = 0u; i < (*server).docCount; i++) {
        if (strcmp((*server).docs[i].uri, uri) == 0) {
            vex_lsp_doc_clear(&(*server).docs[i]);
            if (i + 1u < (*server).docCount) {
                (*server).docs[i] = (*server).docs[(*server).docCount - 1u];
            }
            (*server).docCount = (*server).docCount - 1u;
            break;
        }
    }
}

static void vex_lsp_handle_did_save(VexLspServer *server, FILE *out, const VexJsonVal *params)
{
    const VexJsonVal *td = vex_json_obj_get(params, "textDocument");
    const char *uri = vex_json_as_str(vex_json_obj_get(td, "uri"), nullptr);
    if (!uri) {
        return;
    }
    const char *text = vex_json_as_str(vex_json_obj_get(params, "text"), nullptr);
    VexLspDoc *doc = vex_lsp_find_doc(server, uri);
    if (text) {
        doc = vex_lsp_upsert_doc(server, uri, text, doc ? (*doc).version : 0);
    } else if (doc && (*doc).text) {
        char *copy = vex_lsp_strdup((*doc).text);
        if (copy) {
            doc = vex_lsp_upsert_doc(server, uri, copy, (*doc).version);
            free(copy);
        }
    }
    if (doc) {
        vex_lsp_publish_diagnostics(out, doc);
    }
}

bool vex_lsp_server_init(VexLspServer *server)
{
    if (!server) {
        return false;
    }
    memset(server, 0, sizeof(*server));
    vex_lsp_detect_default_stdlibs(server);
    return true;
}

void vex_lsp_server_destroy(VexLspServer *server)
{
    if (!server) {
        return;
    }
    for (size_t i = 0u; i < (*server).docCount; i++) {
        vex_lsp_doc_clear(&(*server).docs[i]);
    }
    free((*server).docs);
    for (size_t i = 0u; i < (*server).stdlibCount; i++) {
        free((*server).stdlibDirs[i]);
    }
    free((*server).stdlibDirs);
    memset(server, 0, sizeof(*server));
}

int vex_lsp_server_run(VexLspServer *server, FILE *in, FILE *out)
{
    if (!server || !in || !out) {
        return 1;
    }
    for (;;) {
        char *payload = nullptr;
        size_t payloadLen = 0u;
        if (!vex_lsp_read_message(in, &payload, &payloadLen)) {
            break;
        }

        VexJsonArena arena;
        if (!vex_json_arena_init(&arena, 64u * 1024u)) {
            free(payload);
            break;
        }
        VexJsonVal *msg = vex_json_parse(&arena, payload, payloadLen);
        free(payload);
        if (!msg || (*msg).kind != VEX_JSON_OBJECT) {
            vex_json_arena_destroy(&arena);
            continue;
        }

        const char *method = vex_json_as_str(vex_json_obj_get(msg, "method"), "");
        const VexJsonVal *id = vex_json_obj_get(msg, "id");
        const VexJsonVal *params = vex_json_obj_get(msg, "params");

        if (strcmp(method, "initialize") == 0) {
            vex_lsp_handle_initialize(server, out, id, params);
        } else if (strcmp(method, "initialized") == 0) {
            (void) 0;
        } else if (strcmp(method, "shutdown") == 0) {
            (*server).shutdownReq = true;
            vex_lsp_send_result(out, id, "null");
        } else if (strcmp(method, "exit") == 0) {
            vex_json_arena_destroy(&arena);
            return (*server).shutdownReq ? 0 : 1;
        } else if (strcmp(method, "textDocument/didOpen") == 0) {
            vex_lsp_handle_did_open(server, out, params);
        } else if (strcmp(method, "textDocument/didChange") == 0) {
            vex_lsp_handle_did_change(server, out, params);
        } else if (strcmp(method, "textDocument/didSave") == 0) {
            vex_lsp_handle_did_save(server, out, params);
        } else if (strcmp(method, "textDocument/didClose") == 0) {
            vex_lsp_handle_did_close(server, out, params);
        } else if (strcmp(method, "textDocument/documentSymbol") == 0) {
            vex_lsp_handle_document_symbol(server, out, id, params);
        } else if (strcmp(method, "textDocument/hover") == 0) {
            vex_lsp_handle_hover(server, out, id, params);
        } else if (strcmp(method, "textDocument/definition") == 0) {
            vex_lsp_handle_definition(server, out, id, params);
        } else if (strcmp(method, "textDocument/completion") == 0) {
            vex_lsp_handle_completion(server, out, id, params);
        } else if (strcmp(method, "textDocument/signatureHelp") == 0) {
            vex_lsp_handle_signature_help(server, out, id, params);
        } else if (id) {
            vex_lsp_send_result(out, id, "null");
        }

        vex_json_arena_destroy(&arena);
    }
    return (*server).shutdownReq ? 0 : 0;
}
