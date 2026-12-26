#include "cli/cli.h"
#include "substrate/substrate.h"
#include "diag/diag.h"
#include "check/check.h"
#include "doctor/doctor.h"
#include "emit/emit_air_metallib.h"
#include "emit/emit_dxil.h"
#include "emit/emit_ptx.h"
#include "emit/emit_spirv.h"
#include "emit/emit_gpu.h"
#include "front/vex_front.h"
#include "lex/lex.h"
#include "overseer/overseer.h"
#include "instance/annotation.h"
#include "parse/parse.h"
#include "vex_crypto.h"
#include "vex_elf_x86_64.h"
#include "vex_macho_x86_64.h"
#include "vex_pe_x86_64.h"
#include "vex_vm_host.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <mach-o/dyld.h>
#elif defined(_WIN32)
#include <windows.h>
#endif


static bool VexCli_compileSourceAdapter(const char *src, size_t srcLen, const char *virtualName,
                                        bool allowGpuShellOut,
                                        uint8_t **outBytes, size_t *outLen,
                                        char *errBuf, size_t errCap)
{
    return vex_front_compile_source(src, srcLen, virtualName,
                                    nullptr, 0u, allowGpuShellOut,
                                    outBytes, outLen, errBuf, errCap);
}

static bool VexCli_compileFileAdapter(const char *path,
                                      bool allowGpuShellOut,
                                      uint8_t **outBytes, size_t *outLen,
                                      char *errBuf, size_t errCap)
{
    return vex_front_compile_file(path, nullptr, 0u, allowGpuShellOut,
                                  outBytes, outLen, errBuf, errCap);
}

static void VexCli_freeBytesAdapter(uint8_t *bytes)
{
    vex_front_free_bytes(bytes);
}

/**
 * Prints a C string as a JSON-escaped quoted string literal to `out`.
 *
 * @param out destination stream
 * @param s   NUL-terminated string (nullptr treated as empty string)
 */
static fn VexCli_printJsonStr(FILE *out, string s)
{
    fputc('"', out);
    if (s) {
        for (const char *p = s; *p != '\0'; p++) {
            unsigned char c = (unsigned char) *p;
            if (c == '"') {
                fputs("\\\"", out);
            } else if (c == '\\') {
                fputs("\\\\", out);
            } else if (c == '\n') {
                fputs("\\n", out);
            } else if (c == '\r') {
                fputs("\\r", out);
            } else if (c == '\t') {
                fputs("\\t", out);
            } else if (c < 0x20u) {
                fprintf(out, "\\u%04x", (unsigned int) c);
            } else {
                fputc((int) c, out);
            }
        }
    }
    fputc('"', out);
}

/**
 * Diagnostic sink callback recording diagnostics into a `VexCliJsonDiagBag`.
 *
 * @param sev           diagnostic severity
 * @param code          explicit diagnostic code (or empty for raw diagnostics)
 * @param file          source file path (or nullptr)
 * @param line          1-based line number
 * @param col           1-based column number
 * @param formattedLine formatted diagnostic line
 * @param ud            pointer to `VexCliJsonDiagBag`
 */
static fn VexCli_jsonDiagSink(VexDiagSeverity sev, string code, string file,
                              u32 line, u32 col, string formattedLine, void *ud)
{
    VexCliJsonDiagBag *bag = (VexCliJsonDiagBag *) ud;
    if (!bag || !(*bag).arena) {
        return;
    }
    if ((*bag).count == (*bag).cap) {
        bytes next = (*bag).cap > 0u ? (*bag).cap * 2u : 16u;
        (*bag).items = (VexCliJsonDiag *) VexCompilerArena_grow(
            (*bag).arena, (*bag).items,
            (*bag).cap * sizeof(VexCliJsonDiag),
            next * sizeof(VexCliJsonDiag));
        (*bag).cap = next;
    }
    string msgSrc = formattedLine ? formattedLine : "";
    bytes mlen = strlen(msgSrc);
    while (mlen > 0u && (msgSrc[mlen - 1u] == '\n' || msgSrc[mlen - 1u] == '\r')) {
        mlen = mlen - 1u;
    }
    char *msgCopy = (char *) VexCompilerArena_alloc((*bag).arena, mlen + 1u);
    if (mlen > 0u) {
        memcpy(msgCopy, msgSrc, mlen);
    }
    msgCopy[mlen] = '\0';
    string effCode = (code && code[0] != '\0') ? code : "";
    if (effCode[0] == '\0') {
        const char *lb = strchr(msgCopy, '[');
        const char *rb = lb ? strchr(lb + 1, ']') : nullptr;
        if (lb && rb && rb > lb + 1 && (bytes) (rb - lb - 1) <= 48u) {
            bytes clen = (bytes) (rb - lb - 1);
            char *ccopy = (char *) VexCompilerArena_alloc((*bag).arena, clen + 1u);
            memcpy(ccopy, lb + 1, clen);
            ccopy[clen] = '\0';
            effCode = ccopy;
        }
    }
    string fileCopy = "";
    if (file && file[0] != '\0') {
        bytes flen = strlen(file);
        char *fc = (char *) VexCompilerArena_alloc((*bag).arena, flen + 1u);
        memcpy(fc, file, flen + 1u);
        fileCopy = fc;
    }
    VexCliJsonDiag *item = &(*bag).items[(*bag).count];
    (*item).sev = sev;
    (*item).code = effCode;
    (*item).file = fileCopy;
    (*item).line = line;
    (*item).col = col;
    (*item).message = msgCopy;
    (*bag).count = (*bag).count + 1u;
    if (sev == VEX_DIAG_ERR) {
        (*bag).errCount = (*bag).errCount + 1u;
    } else if (sev == VEX_DIAG_WARN) {
        (*bag).warnCount = (*bag).warnCount + 1u;
    }
}

/**
 * Emits the collected JSON diagnostics envelope to stdout.
 *
 * @param bag          captured diagnostic bag
 * @param cmd          active CLI command name
 * @param ok           whether the command succeeded
 * @param filesChecked total number of checked source files
 * @param outputPath   optional built/compacted output artifact path
 */
static fn VexCli_emitJsonReport(readonly VexCliJsonDiagBag *bag, string cmd,
                                bool ok, bytes filesChecked, string outputPath)
{
    fputs("{\"ok\":", stdout);
    fputs(ok ? "true" : "false", stdout);
    fputs(",\"command\":", stdout);
    VexCli_printJsonStr(stdout, cmd ? cmd : "");
    fprintf(stdout, ",\"filesChecked\":%zu,\"errorCount\":%u,\"warningCount\":%u",
            (size_t) filesChecked,
            bag ? (unsigned int) (*bag).errCount : 0u,
            bag ? (unsigned int) (*bag).warnCount : 0u);
    if (outputPath && outputPath[0] != '\0') {
        fputs(",\"output\":", stdout);
        VexCli_printJsonStr(stdout, outputPath);
    }
    fputs(",\"diagnostics\":[", stdout);
    if (bag) {
        for (bytes i = 0u; i < (*bag).count; i++) {
            if (i > 0u) {
                fputc(',', stdout);
            }
            readonly VexCliJsonDiag *d = &(*bag).items[i];
            string sevStr = (*d).sev == VEX_DIAG_ERR ? "error"
                            : ((*d).sev == VEX_DIAG_WARN ? "warning"
                               : ((*d).sev == VEX_DIAG_HINT ? "hint" : "note"));
            fputs("{\"severity\":", stdout);
            VexCli_printJsonStr(stdout, sevStr);
            fputs(",\"code\":", stdout);
            VexCli_printJsonStr(stdout, (*d).code);
            fputs(",\"file\":", stdout);
            VexCli_printJsonStr(stdout, (*d).file);
            fprintf(stdout, ",\"line\":%u,\"col\":%u,\"message\":",
                    (unsigned int) (*d).line, (unsigned int) (*d).col);
            VexCli_printJsonStr(stdout, (*d).message);
            fputc('}', stdout);
        }
    }
    fputs("]}\n", stdout);
}

static fn VexStrVec_push(VexCompilerArena *arena, VexStrVec *vec, string item)
{
    if ((*vec).count == (*vec).cap) {
        bytes next = (*vec).cap > 0u ? (*vec).cap * 2u : 16u;
        (*vec).items = (string*) VexCompilerArena_grow(
            arena, (*vec).items,
            (*vec).cap * sizeof(string),
            next * sizeof(string));
        (*vec).cap = next;
    }
    (*vec).items[(*vec).count] = item;
    (*vec).count = (*vec).count + 1u;
}

static bool VexStrVec_contains(readonly VexStrVec *vec, string item)
{
    for (bytes i = 0u; i < (*vec).count; i++) {
        if (strcmp((*vec).items[i], item) == 0) {
            return true;
        }
    }
    return false;
}

static char *VexCli_readFile(VexCompilerArena *arena, string path, bytes *outLen)
{
    FILE *f = fopen(path, "rb");
    if (!f) {
        return nullptr;
    }

    (discard) fseek(f, 0, SEEK_END);
    i64 sz = ftell(f);
    (discard) fseek(f, 0, SEEK_SET);
    if (sz < 0) {
        fclose(f);
        return nullptr;
    }

    char *buf = (char*) VexCompilerArena_alloc(arena, (bytes) sz + 1u);
    if (!buf) {
        fclose(f);
        return nullptr;
    }

    bytes n = fread(buf, 1u, (bytes) sz, f);
    buf[n] = '\0';
    if (outLen) {
        *outLen = n;
    }
    fclose(f);
    return buf;
}

static bool VexCli_isBuiltinSkip(VexStr name)
{
    return VexStr_equalsC(name, "Class") ||
           VexStr_equalsC(name, "Type") ||
           VexStr_equalsC(name, "Field") ||
           VexStr_equalsC(name, "Console") ||
           VexStr_equalsC(name, "Range") ||
           VexStr_equalsC(name, "Annotation") ||
           VexStr_equalsC(name, "Object") ||
           VexStr_equalsC(name, "Enum") ||
           VexStr_equalsC(name, "ObjC") ||
           VexStr_equalsC(name, "Discrete");
}

static bool VexCli_fileExists(string path)
{
    return access(path, R_OK) == 0;
}

static bool VexCli_endsWith(string s, string suffix)
{
    bytes sl = strlen(s);
    bytes su = strlen(suffix);
    if (sl < su) {
        return false;
    }
    return strcmp(s + (sl - su), suffix) == 0;
}

static string VexCli_dupStr(VexCompilerArena *arena, string s)
{
    bytes len = strlen(s);
    char *copy = (char*) VexCompilerArena_alloc(arena, len + 1u);
    memcpy(copy, s, len + 1u);
    return copy;
}

static i32 VexCli_waitChild(pid_t pid)
{
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno == EINTR) {
            continue;
        }
        return -1;
    }
    if (WIFEXITED(status)) {
        return WEXITSTATUS(status);
    }
    if (WIFSIGNALED(status)) {
        return 128 + WTERMSIG(status);
    }
    return -1;
}

static i32 VexCli_exec(char *const argv[])
{
    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        execvp(argv[0], argv);
        _exit(127);
    }
    return VexCli_waitChild(pid);
}

static i32 VexCli_execExact(char *const argv[])
{
    pid_t pid = fork();
    if (pid < 0) {
        return -1;
    }
    if (pid == 0) {
        execv(argv[0], argv);
        _exit(127);
    }
    return VexCli_waitChild(pid);
}

static string VexCli_safePathArg(VexCompilerArena *arena, string path)
{
    if (!path || (path[0] != '-' && path[0] != '@')) {
        return path;
    }
    bytes len = strlen(path);
    char *buf = (char*) VexCompilerArena_alloc(arena, len + 3u);
    if (!buf) {
        return path;
    }
    buf[0] = '.';
    buf[1] = '/';
    memcpy(buf + 2, path, len + 1u);
    return buf;
}

static bool VexCli_isSafeFlagValue(string v)
{
    if (!v || v[0] == '\0' || v[0] == '-' || v[0] == '@') {
        return false;
    }
    for (bytes i = 0u; v[i] != '\0'; i++) {
        unsigned char c = (unsigned char) v[i];
        if (c <= 0x20u || c == 0x7Fu) {
            return false;
        }
    }
    return true;
}

static fn VexCli_mkdirRecursive(string dir)
{
    char tmp[1024];
    bytes len = strlen(dir);
    if (len == 0u || len >= sizeof(tmp)) {
        return;
    }
    memcpy(tmp, dir, len + 1u);
    for (bytes i = 1u; i < len; i++) {
        if (tmp[i] == '/') {
            tmp[i] = '\0';
            (discard) mkdir(tmp, 0755);
            tmp[i] = '/';
        }
    }
    (discard) mkdir(tmp, 0755);
}

static bool VexCli_fileMatchesPackage(string filePath, string wantPkg, bytes wantLen)
{
    FILE *fp = fopen(filePath, "rb");
    if (!fp) {
        return false;
    }
    char buf[4096];
    bytes n = fread(buf, 1u, sizeof(buf) - 1u, fp);
    fclose(fp);
    buf[n] = '\0';
    bytes pos = 0u;
    while (pos < n) {
        bytes lineEnd = pos;
        while (lineEnd < n && buf[lineEnd] != '\n' && buf[lineEnd] != '\r') {
            lineEnd = lineEnd + 1u;
        }
        bytes p = pos;
        while (p < lineEnd && (buf[p] == ' ' || buf[p] == '\t')) {
            p = p + 1u;
        }
        if (lineEnd - p >= 9u && memcmp(buf + p, "#package", 8u) == 0 &&
            (buf[p + 8u] == ' ' || buf[p + 8u] == '\t')) {
            p = p + 8u;
            while (p < lineEnd && (buf[p] == ' ' || buf[p] == '\t')) {
                p = p + 1u;
            }
            bytes pkgStart = p;
            while (p < lineEnd && buf[p] != ' ' && buf[p] != '\t' && buf[p] != ';') {
                p = p + 1u;
            }
            bytes pkgLen = p - pkgStart;
            return pkgLen == wantLen && memcmp(buf + pkgStart, wantPkg, wantLen) == 0;
        }
        pos = lineEnd;
        while (pos < n && (buf[pos] == '\n' || buf[pos] == '\r')) {
            pos = pos + 1u;
        }
    }
    return false;
}

static bool VexCli_scanDirForPackage(VexCompilerArena *arena, string dirPath,
                                     string wantFile, string wantPkg, bytes wantPkgLen,
                                     u32 depth, string *outPath)
{
    if (depth > 8u) {
        return false;
    }
    DIR *dp = opendir(dirPath);
    if (!dp) {
        return false;
    }
    struct dirent *ent = nullptr;
    char child[1024];
    while ((ent = readdir(dp)) != nullptr) {
        string name = (*ent).d_name;
        if (name[0] == '.') {
            continue;
        }
        snprintf(child, sizeof(child), "%s/%s", dirPath, name);
        struct stat st;
        if (stat(child, &st) != 0) {
            continue;
        }
        if (S_ISDIR(st.st_mode)) {
            if (VexCli_scanDirForPackage(arena, child, wantFile, wantPkg, wantPkgLen, depth + 1u, outPath)) {
                closedir(dp);
                return true;
            }
        } else if (S_ISREG(st.st_mode) && strcmp(name, wantFile) == 0) {
            if (VexCli_fileMatchesPackage(child, wantPkg, wantPkgLen)) {
                closedir(dp);
                *outPath = VexCli_dupStr(arena, child);
                return true;
            }
        }
    }
    closedir(dp);
    return false;
}

static bool VexCli_resolveImportPath(VexCompilerArena *arena, string fromFile,
                                     readonly VexStrVec *stdlibDirs, VexImport imp, string *outPath)
{
    char cand[1024];

    VexStr fileStem = imp.className;
    for (bytes i = imp.path.len; i > 0u; i--) {
        if (imp.path.data[i - 1u] == '.') {
            fileStem.data = imp.path.data + i;
            fileStem.len = imp.path.len - i;
            break;
        }
    }

    string slash = strrchr(fromFile, '/');
    if (slash) {
        bytes dirLen = (bytes) (slash - fromFile);
        snprintf(cand, sizeof(cand), "%.*s/%.*s.vex",
                 (i32) dirLen, fromFile,
                 (i32) fileStem.len, fileStem.data);
        if (VexCli_fileExists(cand)) {
            *outPath = VexCli_dupStr(arena, cand);
            return true;
        }
    } else {
        snprintf(cand, sizeof(cand), "%.*s.vex", (i32) fileStem.len, fileStem.data);
        if (VexCli_fileExists(cand)) {
            *outPath = VexCli_dupStr(arena, cand);
            return true;
        }
    }

    char relPath[512];
    bytes pos = 0u;
    for (bytes i = 0u; i < imp.path.len && pos + 6u < sizeof(relPath); i++) {
        relPath[pos] = imp.path.data[i] == '.' ? '/' : imp.path.data[i];
        pos = pos + 1u;
    }
    memcpy(relPath + pos, ".vex", 5u);

    if (VexCli_fileExists(relPath)) {
        *outPath = VexCli_dupStr(arena, relPath);
        return true;
    }

    for (bytes s = 0u; s < (*stdlibDirs).count; s++) {
        string stdlibDir = (*stdlibDirs).items[s];
        snprintf(cand, sizeof(cand), "%s/%s", stdlibDir, relPath);
        if (VexCli_fileExists(cand)) {
            *outPath = VexCli_dupStr(arena, cand);
            return true;
        }
        if (imp.path.len > 4u && memcmp(imp.path.data, "vex.", 4u) == 0) {
            if (imp.path.len > 13u && memcmp(imp.path.data, "vex.graphics.", 13u) == 0) {
                snprintf(cand, sizeof(cand), "%s/library/graphvex/%s", stdlibDir, relPath + 13);
                if (VexCli_fileExists(cand)) {
                    *outPath = VexCli_dupStr(arena, cand);
                    return true;
                }
            }
            snprintf(cand, sizeof(cand), "%s/library/core/%s", stdlibDir, relPath + 4);
            if (VexCli_fileExists(cand)) {
                *outPath = VexCli_dupStr(arena, cand);
                return true;
            }
            snprintf(cand, sizeof(cand), "%s/library/others/%s", stdlibDir, relPath + 4);
            if (VexCli_fileExists(cand)) {
                *outPath = VexCli_dupStr(arena, cand);
                return true;
            }
            snprintf(cand, sizeof(cand), "%s/core/%s", stdlibDir, relPath + 4);
            if (VexCli_fileExists(cand)) {
                *outPath = VexCli_dupStr(arena, cand);
                return true;
            }
            snprintf(cand, sizeof(cand), "%s/additionals/%s", stdlibDir, relPath + 4);
            if (VexCli_fileExists(cand)) {
                *outPath = VexCli_dupStr(arena, cand);
                return true;
            }
            snprintf(cand, sizeof(cand), "%s/%s", stdlibDir, relPath + 4);
            if (VexCli_fileExists(cand)) {
                *outPath = VexCli_dupStr(arena, cand);
                return true;
            }
        }
        if (imp.path.len > 4u && memcmp(imp.path.data, "vdk.", 4u) == 0) {
            snprintf(cand, sizeof(cand), "%s/library/vdk/%s", stdlibDir, relPath + 4);
            if (VexCli_fileExists(cand)) {
                *outPath = VexCli_dupStr(arena, cand);
                return true;
            }
            snprintf(cand, sizeof(cand), "%s/vdk/%s", stdlibDir, relPath + 4);
            if (VexCli_fileExists(cand)) {
                *outPath = VexCli_dupStr(arena, cand);
                return true;
            }
        }
        if (imp.path.len > 5u && memcmp(imp.path.data, "core.", 5u) == 0) {
            snprintf(cand, sizeof(cand), "%s/library/core/%s", stdlibDir, relPath + 5);
            if (VexCli_fileExists(cand)) {
                *outPath = VexCli_dupStr(arena, cand);
                return true;
            }
            snprintf(cand, sizeof(cand), "%s/%s", stdlibDir, relPath + 5);
            if (VexCli_fileExists(cand)) {
                *outPath = VexCli_dupStr(arena, cand);
                return true;
            }
        }
        snprintf(cand, sizeof(cand), "%s/%.*s.vex",
                 stdlibDir, (i32) fileStem.len, fileStem.data);
        if (VexCli_fileExists(cand)) {
            *outPath = VexCli_dupStr(arena, cand);
            return true;
        }
        if (imp.path.len > fileStem.len + 1u) {
            bytes pkgLen = imp.path.len - fileStem.len - 1u;
            char wantFile[256];
            snprintf(wantFile, sizeof(wantFile), "%.*s.vex", (i32) fileStem.len, fileStem.data);
            char scanRoot[1024];
            snprintf(scanRoot, sizeof(scanRoot), "%s/library", stdlibDir);
            if (VexCli_fileExists(scanRoot) &&
                VexCli_scanDirForPackage(arena, scanRoot, wantFile, imp.path.data, pkgLen, 0u, outPath)) {
                return true;
            }
        }
    }

    return false;
}

static bool VexCli_resolveVexcPath(VexCompilerArena *arena, string fromFile,
                                   readonly VexStrVec *stdlibDirs, VexStr relVexc, string *outPath)
{
    char cand[1024];
    snprintf(cand, sizeof(cand), "%.*s", (i32) relVexc.len, relVexc.data);
    if (VexCli_fileExists(cand)) {
        *outPath = VexCli_dupStr(arena, cand);
        return true;
    }
    string slash = fromFile ? strrchr(fromFile, '/') : nullptr;
    if (slash) {
        bytes dirLen = (bytes) (slash - fromFile);
        snprintf(cand, sizeof(cand), "%.*s/%.*s",
                 (i32) dirLen, fromFile, (i32) relVexc.len, relVexc.data);
        if (VexCli_fileExists(cand)) {
            *outPath = VexCli_dupStr(arena, cand);
            return true;
        }
        snprintf(cand, sizeof(cand), "%.*s/extern/%.*s",
                 (i32) dirLen, fromFile, (i32) relVexc.len, relVexc.data);
        if (VexCli_fileExists(cand)) {
            *outPath = VexCli_dupStr(arena, cand);
            return true;
        }
        snprintf(cand, sizeof(cand), "%.*s/../extern/%.*s",
                 (i32) dirLen, fromFile, (i32) relVexc.len, relVexc.data);
        if (VexCli_fileExists(cand)) {
            *outPath = VexCli_dupStr(arena, cand);
            return true;
        }
    }
    snprintf(cand, sizeof(cand), "extern/%.*s", (i32) relVexc.len, relVexc.data);
    if (VexCli_fileExists(cand)) {
        *outPath = VexCli_dupStr(arena, cand);
        return true;
    }
    for (bytes s = 0u; s < (*stdlibDirs).count; s++) {
        snprintf(cand, sizeof(cand), "%s/%.*s",
                 (*stdlibDirs).items[s], (i32) relVexc.len, relVexc.data);
        if (VexCli_fileExists(cand)) {
            *outPath = VexCli_dupStr(arena, cand);
            return true;
        }
        snprintf(cand, sizeof(cand), "%s/extern/%.*s",
                 (*stdlibDirs).items[s], (i32) relVexc.len, relVexc.data);
        if (VexCli_fileExists(cand)) {
            *outPath = VexCli_dupStr(arena, cand);
            return true;
        }
    }
    return false;
}

static bool VexCli_loadVexcUnit(VexCompilerArena *arena, VexCliVexcTable *vt,
                                VexFile **files, bytes *fileCount, bytes *fileCap,
                                readonly VexStrVec *stdlibDirs,
                                string vexcPath, VexStr alias, bool isDynamic, VexStr *outClassName)
{
    for (bytes i = 0u; i < (*vt).visiting.count; i++) {
        if (strcmp((*vt).visiting.items[i], vexcPath) == 0) {
            vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "error: [VEXC-CYCLE]: circular .vexc dependency involving '%s'\n", vexcPath);
            return false;
        }
    }
    for (bytes i = 0u; i < (*vt).count; i++) {
        if (strcmp((*vt).paths[i], vexcPath) == 0) {
            if (outClassName) {
                *outClassName = (*vt).units[i].className;
            }
            return true;
        }
    }

    VexCompUnit unit;
    if (!vex_compactor_read_file(arena, vexcPath, &unit)) {
        return false;
    }

    bool prefixCollision = false;
    for (bytes i = 0u; i < (*vt).count; i++) {
        if (VexStr_equals((*vt).units[i].symbolPrefix, unit.symbolPrefix)) {
            prefixCollision = true;
            break;
        }
    }
    if (prefixCollision && alias.len > 0u) {
        bytes nl = unit.symbolPrefix.len + 1u + alias.len;
        char *nbuf = (char *) VexCompilerArena_alloc(arena, nl + 1u);
        memcpy(nbuf, unit.symbolPrefix.data, unit.symbolPrefix.len);
        nbuf[unit.symbolPrefix.len] = '_';
        memcpy(nbuf + unit.symbolPrefix.len + 1u, alias.data, alias.len);
        nbuf[nl] = '\0';
        unit.symbolPrefix.data = nbuf;
        unit.symbolPrefix.len = nl;
    }

    VexStrVec_push(arena, &(*vt).visiting, vexcPath);
    for (u32 d = 0u; d < unit.depCount; d++) {
        if (unit.deps[d].kind == (u8) VEX_CDEP_VEXC) {
            string depResolved = nullptr;
            if (!VexCli_resolveVexcPath(arena, vexcPath, stdlibDirs, unit.deps[d].path, &depResolved)) {
                vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "error: [VEXC]: cannot resolve transitive .vexc dependency '%.*s' from '%s'\n",
                        (i32) unit.deps[d].path.len, unit.deps[d].path.data, vexcPath);
                (*vt).visiting.count = (*vt).visiting.count - 1u;
                return false;
            }
            if (!VexCli_loadVexcUnit(arena, vt, files, fileCount, fileCap,
                                     stdlibDirs, depResolved, unit.deps[d].alias, false, nullptr)) {
                (*vt).visiting.count = (*vt).visiting.count - 1u;
                return false;
            }
        }
    }
    (*vt).visiting.count = (*vt).visiting.count - 1u;

    if ((*vt).count == (*vt).cap) {
        bytes next = (*vt).cap > 0u ? (*vt).cap * 2u : 8u;
        (*vt).units = (VexCompUnit *) VexCompilerArena_grow(
            arena, (*vt).units, (*vt).cap * sizeof(VexCompUnit), next * sizeof(VexCompUnit));
        (*vt).paths = (string *) VexCompilerArena_grow(
            arena, (*vt).paths, (*vt).cap * sizeof(string), next * sizeof(string));
        (*vt).isDynamic = (bool *) VexCompilerArena_grow(
            arena, (*vt).isDynamic, (*vt).cap * sizeof(bool), next * sizeof(bool));
        (*vt).cap = next;
    }
    (*vt).units[(*vt).count] = unit;
    (*vt).paths[(*vt).count] = vexcPath;
    (*vt).isDynamic[(*vt).count] = isDynamic;
    (*vt).count = (*vt).count + 1u;

    if (*fileCount == *fileCap) {
        bytes next = *fileCap > 0u ? *fileCap * 2u : 32u;
        *files = (VexFile *) VexCompilerArena_grow(
            arena, *files, *fileCap * sizeof(VexFile), next * sizeof(VexFile));
        *fileCap = next;
    }
    (discard) vex_compactor_to_vex_file(arena, &(*vt).units[(*vt).count - 1u],
                                        vexcPath, alias, &(*files)[*fileCount]);
    *fileCount = *fileCount + 1u;
    if (outClassName) {
        *outClassName = unit.className;
    }
    return true;
}

static fn VexCli_printUsage(void)
{
    vex_note_cli_usage_vexc_lex_file_vex();
}

static bool VexCli_strEndsWithC(VexStr s, string suffix)
{
    bytes sl = strlen(suffix);
    if (s.len < sl) {
        return false;
    }
    return memcmp(s.data + (s.len - sl), suffix, sl) == 0;
}


static string VexCli_detectExePath(VexCompilerArena *arena)
{
    char raw[PATH_MAX];
    memset(raw, 0, sizeof(raw));
#if defined(__APPLE__)
    uint32_t sz = (uint32_t) sizeof(raw);
    if (_NSGetExecutablePath(raw, &sz) != 0) {
        return nullptr;
    }
    char resolved[PATH_MAX];
    if (realpath(raw, resolved) != nullptr) {
        return VexCli_dupStr(arena, resolved);
    }
    return VexCli_dupStr(arena, raw);
#elif defined(_WIN32)
    DWORD n = GetModuleFileNameA(NULL, raw, (DWORD) sizeof(raw));
    if (n == 0u || n >= (DWORD) sizeof(raw)) {
        return nullptr;
    }
    return VexCli_dupStr(arena, raw);
#else
    ssize_t n = readlink("/proc/self/exe", raw, sizeof(raw) - 1u);
    if (n <= 0) {
        return nullptr;
    }
    raw[n] = '\0';
    char resolved[PATH_MAX];
    if (realpath(raw, resolved) != nullptr) {
        return VexCli_dupStr(arena, resolved);
    }
    return VexCli_dupStr(arena, raw);
#endif
}

/**
 * Detects the active macOS SDK root without invoking clang.
 * @param arena compiler arena for path duplication
 * @return SDK path string, or nullptr if not found
 */
static string VexCli_detectMacSdk(VexCompilerArena *arena)
{
    string envSdk = getenv("SDKROOT");
    if (envSdk && envSdk[0] != '\0' && VexCli_fileExists(envSdk)) {
        return VexCli_dupStr(arena, envSdk);
    }
    static readonly string knownSdks[] = {
        "/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk",
        "/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk",
    };
    for (bytes i = 0u; i < sizeof(knownSdks) / sizeof(knownSdks[0]); i++) {
        if (VexCli_fileExists(knownSdks[i])) {
            return knownSdks[i];
        }
    }
    FILE *pipe = popen("xcrun --show-sdk-path 2>/dev/null", "r");
    if (!pipe) {
        return nullptr;
    }
    char buf[PATH_MAX];
    memset(buf, 0, sizeof(buf));
    char *line = fgets(buf, (i32) sizeof(buf), pipe);
    (discard) pclose(pipe);
    if (!line) {
        return nullptr;
    }
    bytes len = strlen(buf);
    while (len > 0u && (buf[len - 1u] == '\n' || buf[len - 1u] == '\r')) {
        buf[len - 1u] = '\0';
        len = len - 1u;
    }
    if (len == 0u || !VexCli_fileExists(buf)) {
        return nullptr;
    }
    return VexCli_dupStr(arena, buf);
}

static string VexCli_detectVexHome(VexCompilerArena *arena)
{
    string envHome = getenv("VEX_HOME");
    if (envHome && envHome[0] != '\0') {
        return VexCli_dupStr(arena, envHome);
    }
    string exePath = VexCli_detectExePath(arena);
    if (!exePath) {
        return nullptr;
    }
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s", exePath);
    for (bytes step = 0u; step < 6u; step++) {
        char *sl = strrchr(dir, '/');
        char *bs = strrchr(dir, '\\');
        if (bs && (!sl || bs > sl)) {
            sl = bs;
        }
        if (!sl) {
            break;
        }
        if (sl == dir) {
            dir[1] = '\0';
        } else {
            *sl = '\0';
        }
        char probeLibCore[PATH_MAX];
        char probeCore[PATH_MAX];
        char probeRt[PATH_MAX];
        char probeRt2[PATH_MAX];
        snprintf(probeLibCore, sizeof(probeLibCore), "%s/library/core/lang/Console.vex", dir);
        snprintf(probeCore, sizeof(probeCore), "%s/core/lang/Console.vex", dir);
        snprintf(probeRt, sizeof(probeRt), "%s/language/runtime/vex_runtime.h", dir);
        snprintf(probeRt2, sizeof(probeRt2), "%s/runtime/vex_runtime.h", dir);
        if ((VexCli_fileExists(probeLibCore) || VexCli_fileExists(probeCore)) &&
            (VexCli_fileExists(probeRt) || VexCli_fileExists(probeRt2))) {
            return VexCli_dupStr(arena, dir);
        }
        if (dir[0] == '/' && dir[1] == '\0') {
            break;
        }
    }
    return nullptr;
}

static i32 VexCli_runInstall(VexCompilerArena *arena)
{
    string exePath = VexCli_detectExePath(arena);
    if (!exePath) {
        vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: could not locate own executable path\n");
        return 1;
    }
#if defined(_WIN32)
    char exeDir[PATH_MAX];
    snprintf(exeDir, sizeof(exeDir), "%s", exePath);
    char *sl = strrchr(exeDir, '\\');
    if (!sl) {
        sl = strrchr(exeDir, '/');
    }
    if (!sl) {
        vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: invalid executable directory\n");
        return 1;
    }
    *sl = '\0';
    HKEY hKey = NULL;
    if (RegOpenKeyExA(HKEY_CURRENT_USER, "Environment", 0, KEY_READ | KEY_WRITE, &hKey) != ERROR_SUCCESS) {
        vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: failed to open HKCU\\Environment registry key\n");
        return 1;
    }
    char curPath[32768];
    DWORD curLen = (DWORD) sizeof(curPath);
    DWORD regType = REG_EXPAND_SZ;
    if (RegQueryValueExA(hKey, "Path", NULL, &regType, (LPBYTE) curPath, &curLen) != ERROR_SUCCESS) {
        curPath[0] = '\0';
    }
    if (strstr(curPath, exeDir) == nullptr) {
        char nextPath[32768];
        if (curPath[0] != '\0') {
            snprintf(nextPath, sizeof(nextPath), "%s;%s", curPath, exeDir);
        } else {
            snprintf(nextPath, sizeof(nextPath), "%s", exeDir);
        }
        RegSetValueExA(hKey, "Path", 0, REG_EXPAND_SZ, (const BYTE *) nextPath, (DWORD) strlen(nextPath) + 1u);
        SendMessageTimeoutA(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM) "Environment", SMTO_ABORTIFHUNG, 3000, NULL);
        printf("vexc: added '%s' to user PATH (open a new terminal to use 'vexc')\n", exeDir);
    } else {
        printf("vexc: '%s' is already on user PATH\n", exeDir);
    }
    RegCloseKey(hKey);
    return 0;
#else
    string home = getenv("HOME");
    if (!home || home[0] == '\0') {
        vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: HOME environment variable is not set\n");
        return 1;
    }
    char binDir[PATH_MAX];
    char linkPath[PATH_MAX];
    snprintf(binDir, sizeof(binDir), "%s/.local/bin", home);
    snprintf(linkPath, sizeof(linkPath), "%s/vexc", binDir);
    VexCli_mkdirRecursive(binDir);
    (discard) unlink(linkPath);
    if (symlink(exePath, linkPath) != 0) {
        vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: failed to link '%s' to '%s'\n", linkPath, exePath);
        return 1;
    }
    string pathEnv = getenv("PATH");
    bool inPath = (pathEnv != nullptr) && (strstr(pathEnv, binDir) != nullptr);
    if (!inPath) {
        char rcPath[PATH_MAX];
#if defined(__APPLE__)
        snprintf(rcPath, sizeof(rcPath), "%s/.zshrc", home);
#else
        snprintf(rcPath, sizeof(rcPath), "%s/.bashrc", home);
#endif
        bytes rcLen = 0u;
        char *rcBuf = VexCli_readFile(arena, rcPath, &rcLen);
        bool alreadyInRc = (rcBuf != nullptr) && (strstr(rcBuf, ".local/bin") != nullptr);
        if (!alreadyInRc) {
            FILE *fp = fopen(rcPath, "ab");
            if (fp) {
                fprintf(fp, "\nexport PATH=\"$HOME/.local/bin:$PATH\"\n");
                fclose(fp);
                printf("vexc: added ~/.local/bin to '%s'\n", rcPath);
            }
        }
    }
    printf("vexc: installed '%s' to '%s'\n", linkPath, exePath);
    return 0;
#endif
}


/**
 * Appends a macOS framework name to the linker list if not already present.
 * @param arena      compiler arena for vector growth
 * @param frameworks target list of framework names
 * @param name       framework name without extension
 */
static fn VexCli_addAutoFramework(VexCompilerArena *arena, VexStrVec *frameworks, string name)
{
    if (!VexStrVec_contains(frameworks, name)) {
        VexStrVec_push(arena, frameworks, name);
    }
}

/**
 * Appends a library name to the linker list if not already present.
 * @param arena    compiler arena for vector growth
 * @param linkLibs target list of library names
 * @param name     library name without -l prefix
 */
static fn VexCli_addAutoLinkLib(VexCompilerArena *arena, VexStrVec *linkLibs, string name)
{
    if (!VexStrVec_contains(linkLibs, name)) {
        VexStrVec_push(arena, linkLibs, name);
    }
}

i32 VexCli_run(int argc, char **argv)
{
    if (argc < 2) {
        VexCli_printUsage();
        return 1;
    }

    VexCompilerArena arena;
    if (!VexCompilerArena_init(&arena, VEXC_ARENA_CAP)) {
        vex_err_cli_failed_initialize_compiler_arena();
        return 1;
    }

    string cmd = argv[1];
    if (strcmp(cmd, "install") == 0) {
        i32 rc = VexCli_runInstall(&arena);
        VexCompilerArena_destroy(&arena);
        return rc;
    }
    if (argc < 3) {
        VexCli_printUsage();
        VexCompilerArena_destroy(&arena);
        return 1;
    }

    if (strcmp(cmd, "lex") == 0) {
        bytes srcLen = 0u;
        char *src = VexCli_readFile(&arena, argv[2], &srcLen);
        if (!src) {
            vex_err_cli_cannot_open(argv[2]);
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        VexTokenList toks;
        bool ok = vex_lex_all(&arena, src, srcLen, argv[2], &toks);
        for (bytes i = 0u; i < toks.count; i++) {
            printf("%4u:%-3u %-14s '%.*s'\n",
                   toks.items[i].line, toks.items[i].col,
                   vex_token_kind_name(toks.items[i].kind),
                   (i32) toks.items[i].len, toks.items[i].start);
        }
        VexCompilerArena_destroy(&arena);
        return ok ? 0 : 1;
    }

    if (strcmp(cmd, "parse") == 0) {
        bytes srcLen = 0u;
        char *src = VexCli_readFile(&arena, argv[2], &srcLen);
        if (!src) {
            vex_err_cli_cannot_open(argv[2]);
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        VexTokenList toks;
        if (!vex_lex_all(&arena, src, srcLen, argv[2], &toks)) {
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        VexFile file;
        bool ok = vex_parse_file(&arena, &toks, argv[2], src, &file);
        if (ok) {
            vex_file_dump_ast(&file);
        }
        VexCompilerArena_destroy(&arena);
        return ok ? 0 : 1;
    }

    if (strcmp(cmd, "dump") == 0) {
        VexCompUnit unit;
        bool ok = vex_compactor_read_file(&arena, argv[2], &unit);
        if (ok) {
            vex_compactor_dump(&unit, stdout);
        }
        VexCompilerArena_destroy(&arena);
        return ok ? 0 : 1;
    }

    if (strcmp(cmd, "doc") == 0) {
        bool ok = false;
        VexCompUnit unit;
        if (VexCli_endsWith(argv[2], ".vexc")) {
            ok = vex_compactor_read_file(&arena, argv[2], &unit);
            if (ok) {
                vex_compactor_print_docs(&unit, stdout);
            }
        } else {
            bytes srcLen = 0u;
            char *src = VexCli_readFile(&arena, argv[2], &srcLen);
            if (!src) {
                vex_err_cli_cannot_open(argv[2]);
            } else {
                VexTokenList toks;
                VexFile file;
                if (vex_lex_all(&arena, src, srcLen, argv[2], &toks) &&
                    vex_parse_file(&arena, &toks, argv[2], src, &file)) {
                    ok = vex_compactor_pack_file(&arena, nullptr, nullptr, &file, &unit);
                    if (ok) {
                        vex_compactor_print_docs(&unit, stdout);
                    }
                }
            }
        }
        VexCompilerArena_destroy(&arena);
        return ok ? 0 : 1;
    }

    if (strcmp(cmd, "asm") == 0) {
        VexCompUnit unit;
        bool ok = vex_compactor_read_file(&arena, argv[2], &unit);
        if (ok) {
            FILE *out = stdout;
            string outPath = nullptr;
            for (int i = 3; i < argc; i++) {
                if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
                    outPath = argv[++i];
                }
            }
            if (outPath) {
                out = fopen(outPath, "wb");
                if (!out) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: cannot open '%s' for writing\n", outPath);
                    VexCompilerArena_destroy(&arena);
                    return 1;
                }
            }
            ok = vex_compactor_emit_arm64_macos(&unit, out, true);
            if (outPath) {
                fclose(out);
            }
        }
        VexCompilerArena_destroy(&arena);
        return ok ? 0 : 1;
    }

    if (strcmp(cmd, "metallib") == 0) {
        string vexcPath = nullptr;
        string outPath = nullptr;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
                outPath = argv[++i];
            } else if (!vexcPath) {
                vexcPath = argv[i];
            }
        }
        if (!vexcPath || !outPath) {
            vex_diag_emit_raw(VEX_DIAG_NOTE, nullptr, 0u, 0u, "usage: vexc metallib <file.vexc> -o <out.metallib>\n");
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        VexCompUnit unit;
        bool ok = vex_compactor_read_file(&arena, vexcPath, &unit);
        if (ok) {
            VexAirMetallib lib;
            u32 fnCount = 0u;
            ok = vex_air_emit_unit_metallib(&arena, &unit, &lib, &fnCount);
            if (!ok) {
                vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: no #discrete shader methods found or AIR emission failed in '%s'\n", vexcPath);
            } else {
                FILE *fp = fopen(outPath, "wb");
                if (!fp) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: cannot open '%s' for writing\n", outPath);
                    ok = false;
                } else {
                    bytes written = fwrite(lib.data, 1u, lib.len, fp);
                    fclose(fp);
                    ok = (written == lib.len);
                    if (ok) {
                        printf("vexc: emitted AIR .metallib '%s' (%u shader(s), %zu bytes)\n", outPath, fnCount, lib.len);
                    }
                }
            }
        }
        VexCompilerArena_destroy(&arena);
        return ok ? 0 : 1;
    }

    if (strcmp(cmd, "spirv") == 0) {
        string vexcPath = nullptr;
        string outPath = nullptr;
        string methFilter = nullptr;
        i32 stageOverride = -1;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
                outPath = argv[++i];
            } else if (strncmp(argv[i], "--method=", 9) == 0) {
                methFilter = argv[i] + 9;
            } else if (strncmp(argv[i], "--stage=", 8) == 0) {
                if (strcmp(argv[i] + 8, "compute") == 0) {
                    stageOverride = (i32) VEX_SPV_STAGE_COMPUTE;
                } else if (strcmp(argv[i] + 8, "fragment") == 0) {
                    stageOverride = (i32) VEX_SPV_STAGE_FRAGMENT;
                } else {
                    vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u,
                                      "vexc: unknown spirv stage '%s' (expected compute or fragment)\n", argv[i] + 8);
                    VexCompilerArena_destroy(&arena);
                    return 1;
                }
            } else if (!vexcPath) {
                vexcPath = argv[i];
            }
        }
        if (!vexcPath || !outPath) {
            vex_diag_emit_raw(VEX_DIAG_NOTE, nullptr, 0u, 0u,
                              "usage: vexc spirv <file.vexc> -o <out.spv> [--method=<name>] [--stage=compute|fragment]\n");
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        VexCompUnit unit;
        bool ok = vex_compactor_read_file(&arena, vexcPath, &unit);
        if (ok) {
            VexSpvModule mod;
            memset(&mod, 0, sizeof(mod));
            VexStr emittedName = VexStr_fromC("");
            VexStr filterStr = methFilter ? VexStr_fromC(methFilter) : VexStr_fromC("");
            ok = vex_spirv_emit_unit(&arena, &unit, filterStr, stageOverride, &mod, &emittedName);
            if (!ok) {
                vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u,
                                  "vexc: no matching #discrete shader method found or SPIR-V emission failed in '%s'\n", vexcPath);
            } else {
                FILE *fp = fopen(outPath, "wb");
                if (!fp) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: cannot open '%s' for writing\n", outPath);
                    ok = false;
                } else {
                    bytes written = fwrite(mod.data, 1u, mod.len, fp);
                    fclose(fp);
                    ok = (written == mod.len);
                    if (ok) {
                        printf("vexc: emitted SPIR-V 1.3 '%s' (method '%.*s', %zu bytes, zero-glslang)\n",
                               outPath, (i32) emittedName.len, emittedName.data, mod.len);
                    }
                }
            }
        }
        VexCompilerArena_destroy(&arena);
        return ok ? 0 : 1;
    }

    if (strcmp(cmd, "ptx") == 0) {
        string vexcPath = nullptr;
        string outPath = nullptr;
        string methFilter = nullptr;
        string smArch = "sm_75";
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
                outPath = argv[++i];
            } else if (strncmp(argv[i], "--method=", 9) == 0) {
                methFilter = argv[i] + 9;
            } else if (strncmp(argv[i], "--arch=", 7) == 0) {
                smArch = argv[i] + 7;
            } else if (!vexcPath) {
                vexcPath = argv[i];
            }
        }
        if (!vexcPath || !outPath) {
            vex_diag_emit_raw(VEX_DIAG_NOTE, nullptr, 0u, 0u,
                              "usage: vexc ptx <file.vexc> -o <out.ptx> [--method=<name>] [--arch=sm_75]\n");
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        VexCompUnit unit;
        bool ok = vex_compactor_read_file(&arena, vexcPath, &unit);
        if (ok) {
            VexPtxModule mod;
            memset(&mod, 0, sizeof(mod));
            VexStr emittedName = VexStr_fromC("");
            VexStr filterStr = methFilter ? VexStr_fromC(methFilter) : VexStr_fromC("");
            ok = vex_ptx_emit_unit(&arena, &unit, filterStr, VexStr_fromC(smArch), &mod, &emittedName);
            if (!ok) {
                vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u,
                                  "vexc: no matching #discrete kernel method found or PTX emission failed in '%s'\n", vexcPath);
            } else {
                FILE *fp = fopen(outPath, "wb");
                if (!fp) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: cannot open '%s' for writing\n", outPath);
                    ok = false;
                } else {
                    bytes written = fwrite(mod.data, 1u, mod.len, fp);
                    fclose(fp);
                    ok = (written == mod.len);
                    if (ok) {
                        printf("vexc: emitted CUDA PTX 7.5 '%s' (kernel '%.*s', %s, %zu bytes, zero-nvcc)\n",
                               outPath, (i32) emittedName.len, emittedName.data, smArch, mod.len);
                    }
                }
            }
        }
        VexCompilerArena_destroy(&arena);
        return ok ? 0 : 1;
    }

    if (strcmp(cmd, "dxil") == 0) {
        string vexcPath = nullptr;
        string outPath = nullptr;
        string methFilter = nullptr;
        i32 stageOverride = -1;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
                outPath = argv[++i];
            } else if (strncmp(argv[i], "--method=", 9) == 0) {
                methFilter = argv[i] + 9;
            } else if (strncmp(argv[i], "--stage=", 8) == 0) {
                if (strcmp(argv[i] + 8, "compute") == 0) {
                    stageOverride = (i32) VEX_DXIL_STAGE_COMPUTE;
                } else if (strcmp(argv[i] + 8, "pixel") == 0 || strcmp(argv[i] + 8, "fragment") == 0) {
                    stageOverride = (i32) VEX_DXIL_STAGE_PIXEL;
                } else {
                    vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u,
                                      "vexc: unknown dxil stage '%s' (expected compute or pixel)\n", argv[i] + 8);
                    VexCompilerArena_destroy(&arena);
                    return 1;
                }
            } else if (!vexcPath) {
                vexcPath = argv[i];
            }
        }
        if (!vexcPath || !outPath) {
            vex_diag_emit_raw(VEX_DIAG_NOTE, nullptr, 0u, 0u,
                              "usage: vexc dxil <file.vexc> -o <out.dxil> [--method=<name>] [--stage=compute|pixel]\n");
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        VexCompUnit unit;
        bool ok = vex_compactor_read_file(&arena, vexcPath, &unit);
        if (ok) {
            VexDxilContainer cont;
            memset(&cont, 0, sizeof(cont));
            VexStr emittedName = VexStr_fromC("");
            VexStr filterStr = methFilter ? VexStr_fromC(methFilter) : VexStr_fromC("");
            ok = vex_dxil_emit_unit(&arena, &unit, filterStr, stageOverride, &cont, &emittedName);
            if (!ok) {
                vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u,
                                  "vexc: no matching #discrete shader method found or DXIL emission failed in '%s'\n", vexcPath);
            } else {
                FILE *fp = fopen(outPath, "wb");
                if (!fp) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: cannot open '%s' for writing\n", outPath);
                    ok = false;
                } else {
                    bytes written = fwrite(cont.data, 1u, cont.len, fp);
                    fclose(fp);
                    ok = (written == cont.len);
                    if (ok) {
                        printf("vexc: emitted DX12 DXBC/DXIL '%s' (method '%.*s', %zu bytes, zero-dxc)\n",
                               outPath, (i32) emittedName.len, emittedName.data, cont.len);
                    }
                }
            }
        }
        VexCompilerArena_destroy(&arena);
        return ok ? 0 : 1;
    }

    if (strcmp(cmd, "keygen") == 0) {
        string privPath = nullptr;
        string pubPath = nullptr;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
                privPath = argv[++i];
            } else if (strcmp(argv[i], "--pub") == 0 && i + 1 < argc) {
                pubPath = argv[++i];
            }
        }
        if (!privPath) {
            vex_diag_emit_raw(VEX_DIAG_NOTE, nullptr, 0u, 0u, "usage: vexc keygen -o <priv.key> [--pub <pub.key>]\n");
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        u8 seed[32];
        u8 pub[32];
        if (!vex_ed25519_keypair(seed, pub)) {
            vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "error: [VEX-SIG]: failed to generate Ed25519 keypair\n");
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        char seedHex[65];
        char pubHex[65];
        vex_hex_encode(seed, 32u, seedHex);
        vex_hex_encode(pub, 32u, pubHex);
        FILE *fp = fopen(privPath, "wb");
        if (!fp) {
            vex_crypto_wipe(seed, sizeof(seed));
            vex_crypto_wipe(seedHex, sizeof(seedHex));
            vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "error: [VEX-SIG]: cannot write private key '%s'\n", privPath);
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        bool ok = (fprintf(fp, "%s\n", seedHex) > 0);
        fclose(fp);
        (discard) chmod(privPath, 0600);
        vex_crypto_wipe(seed, sizeof(seed));
        vex_crypto_wipe(seedHex, sizeof(seedHex));
        char pubDef[1024];
        string outPub = pubPath;
        if (!outPub) {
            snprintf(pubDef, sizeof(pubDef), "%s.pub", privPath);
            outPub = pubDef;
        }
        FILE *pfp = fopen(outPub, "wb");
        if (!pfp || fprintf(pfp, "%s\n", pubHex) <= 0) {
            ok = false;
        }
        if (pfp) {
            fclose(pfp);
        }
        if (ok) {
            printf("%s\n", pubHex);
        }
        VexCompilerArena_destroy(&arena);
        return ok ? 0 : 1;
    }

    if (strcmp(cmd, "sign") == 0) {
        string inPath = nullptr;
        string outPath = nullptr;
        string keySpec = nullptr;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--key") == 0 && i + 1 < argc) {
                keySpec = argv[++i];
            } else if (strncmp(argv[i], "--key=", 6) == 0) {
                keySpec = argv[i] + 6;
            } else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
                outPath = argv[++i];
            } else if (!inPath) {
                inPath = argv[i];
            }
        }
        if (!inPath || !keySpec) {
            vex_diag_emit_raw(VEX_DIAG_NOTE, nullptr, 0u, 0u, "usage: vexc sign <file.vexc> --key <priv.key|hex> [-o <out.vexc>]\n");
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        if (!outPath) {
            outPath = inPath;
        }
        u8 seed[32];
        u8 pub[32];
        if (!vex_crypto_load_key32(keySpec, seed)) {
            vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "error: [VEX-SIG]: invalid private key '%s'\n", keySpec);
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        vex_ed25519_pubkey_from_seed(seed, pub);
        bool ok = vex_vexc_sign_file(inPath, outPath, seed);
        vex_crypto_wipe(seed, sizeof(seed));
        if (!ok) {
            vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "error: [VEX-SIG]: failed to sign '%s'\n", inPath);
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        char pubHex[65];
        vex_hex_encode(pub, 32u, pubHex);
        printf("vexc: signed '%s' (ed25519 pub=%s)\n", outPath, pubHex);
        VexCompilerArena_destroy(&arena);
        return 0;
    }

    if (strcmp(cmd, "verify") == 0) {
        bool selfTest = false;
        string inPath = nullptr;
        string pubSpec = nullptr;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--self-test") == 0) {
                selfTest = true;
            } else if (strcmp(argv[i], "--pub") == 0 && i + 1 < argc) {
                pubSpec = argv[++i];
            } else if (strncmp(argv[i], "--pub=", 6) == 0) {
                pubSpec = argv[i] + 6;
            } else if (!inPath) {
                inPath = argv[i];
            }
        }
        if (selfTest) {
            bool ok = vex_ed25519_self_test();
            if (ok) {
                printf("vexc: Ed25519 RFC 8032 self-test OK (3/3 vectors + bit-flip checks)\n");
            } else {
                vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "error: [VEX-SIG]: Ed25519 RFC 8032 self-test FAILED\n");
            }
            VexCompilerArena_destroy(&arena);
            return ok ? 0 : 1;
        }
        if (!inPath) {
            vex_diag_emit_raw(VEX_DIAG_NOTE, nullptr, 0u, 0u, "usage: vexc verify <file.vexc> [--pub <pub.key|hex>] | vexc verify --self-test\n");
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        u8 expPub[32];
        const u8 *expPtr = nullptr;
        if (pubSpec) {
            if (!vex_crypto_load_key32(pubSpec, expPub)) {
                vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "error: [VEX-SIG]: invalid public key '%s'\n", pubSpec);
                VexCompilerArena_destroy(&arena);
                return 1;
            }
            expPtr = expPub;
        }
        bool hasSig = false;
        u8 signerPub[32];
        bool ok = vex_vexc_verify_file(inPath, expPtr, &hasSig, signerPub);
        if (!ok) {
            if (!hasSig) {
                vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "error: [VEX-SIG]: '%s' is unsigned\n", inPath);
            } else {
                vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "error: [VEX-SIG]: signature verification failed for '%s'\n", inPath);
            }
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        char pubHex[65];
        vex_hex_encode(signerPub, 32u, pubHex);
        printf("vexc: verified '%s' (ed25519 pub=%s)\n", inPath, pubHex);
        VexCompilerArena_destroy(&arena);
        return 0;
    }

    if (strcmp(cmd, "macho") == 0) {
        string vexcPath = nullptr;
        string outPath = nullptr;
        string targetArch = nullptr;
        bool untrusted = false;
        const char *extras[32];
        const char *searchDirs[32];
        uint32_t extraCount = 0u;
        uint32_t searchDirCount = 0u;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
                outPath = argv[++i];
            } else if (strncmp(argv[i], "--target=", 9) == 0) {
                targetArch = argv[i] + 9;
            } else if (strcmp(argv[i], "--target") == 0 && i + 1 < argc) {
                targetArch = argv[++i];
            } else if (strcmp(argv[i], "--untrusted") == 0) {
                untrusted = true;
            } else if (strncmp(argv[i], "--load=", 7) == 0 && extraCount < 32u) {
                extras[extraCount++] = argv[i] + 7;
            } else if (strcmp(argv[i], "-L") == 0 && i + 1 < argc && searchDirCount < 32u) {
                searchDirs[searchDirCount++] = argv[++i];
            } else if (!vexcPath) {
                vexcPath = argv[i];
            }
        }
        if (!vexcPath || !outPath) {
            VexCli_printUsage();
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        bool ok = false;
        if (targetArch && (strcmp(targetArch, "x86_64") == 0 ||
                           strcmp(targetArch, "x86_64-macos") == 0 ||
                           strcmp(targetArch, "macos-x86_64") == 0)) {
            ok = vex_macho_x86_64_emit_vexc_file_ex(vexcPath, outPath,
                                                    extras, extraCount, searchDirs, searchDirCount);
        } else if (!targetArch || strcmp(targetArch, "arm64") == 0 ||
                   strcmp(targetArch, "arm64-macos") == 0 ||
                   strcmp(targetArch, "macos-arm64") == 0) {
            ok = vex_macho_emit_vexc_file_ex(vexcPath, outPath, untrusted,
                                             extras, extraCount, searchDirs, searchDirCount);
        } else {
            vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u,
                              "vexc: unsupported macho target '%s' (expected macos-arm64 or macos-x86_64)\n",
                              targetArch);
            ok = false;
        }
        VexCompilerArena_destroy(&arena);
        return ok ? 0 : 1;
    }

    if (strcmp(cmd, "elf") == 0) {
        string vexcPath = nullptr;
        string outPath = nullptr;
        const char *extras[32];
        const char *searchDirs[32];
        uint32_t extraCount = 0u;
        uint32_t searchDirCount = 0u;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
                outPath = argv[++i];
            } else if (strncmp(argv[i], "--load=", 7) == 0 && extraCount < 32u) {
                extras[extraCount++] = argv[i] + 7;
            } else if (strcmp(argv[i], "-L") == 0 && i + 1 < argc && searchDirCount < 32u) {
                searchDirs[searchDirCount++] = argv[++i];
            } else if (!vexcPath) {
                vexcPath = argv[i];
            }
        }
        if (!vexcPath || !outPath) {
            vex_diag_emit_raw(VEX_DIAG_NOTE, nullptr, 0u, 0u,
                              "usage: vexc elf <file.vexc> -o <out> [--load=<dep.vexc>] [-L <dir>]\n");
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        bool ok = vex_elf_x86_64_emit_vexc_file_ex(vexcPath, outPath,
                                                   extras, extraCount, searchDirs, searchDirCount);
        if (ok) {
            printf("vexc: emitted Linux x86_64 ELF64 '%s' (zero-clang)\n", outPath);
        }
        VexCompilerArena_destroy(&arena);
        return ok ? 0 : 1;
    }

    if (strcmp(cmd, "pe") == 0) {
        string vexcPath = nullptr;
        string outPath = nullptr;
        const char *extras[32];
        const char *searchDirs[32];
        uint32_t extraCount = 0u;
        uint32_t searchDirCount = 0u;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
                outPath = argv[++i];
            } else if (strncmp(argv[i], "--load=", 7) == 0 && extraCount < 32u) {
                extras[extraCount++] = argv[i] + 7;
            } else if (strcmp(argv[i], "-L") == 0 && i + 1 < argc && searchDirCount < 32u) {
                searchDirs[searchDirCount++] = argv[++i];
            } else if (!vexcPath) {
                vexcPath = argv[i];
            }
        }
        if (!vexcPath || !outPath) {
            vex_diag_emit_raw(VEX_DIAG_NOTE, nullptr, 0u, 0u,
                              "usage: vexc pe <file.vexc> -o <out.exe> [--load=<dep.vexc>] [-L <dir>]\n");
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        bool ok = vex_pe_x86_64_emit_vexc_file_ex(vexcPath, outPath,
                                                  extras, extraCount, searchDirs, searchDirCount);
        if (ok) {
            printf("vexc: emitted Windows x86_64 PE32+ '%s' (zero-clang)\n", outPath);
        }
        VexCompilerArena_destroy(&arena);
        return ok ? 0 : 1;
    }

    if (strcmp(cmd, "obj") == 0) {
        string vexcPath = nullptr;
        string outPath = nullptr;
        bool untrusted = false;
        const char *extras[32];
        const char *searchDirs[32];
        uint32_t extraCount = 0u;
        uint32_t searchDirCount = 0u;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
                outPath = argv[++i];
            } else if (strcmp(argv[i], "--untrusted") == 0) {
                untrusted = true;
            } else if (strncmp(argv[i], "--load=", 7) == 0 && extraCount < 32u) {
                extras[extraCount++] = argv[i] + 7;
            } else if (strcmp(argv[i], "-L") == 0 && i + 1 < argc && searchDirCount < 32u) {
                searchDirs[searchDirCount++] = argv[++i];
            } else if (!vexcPath) {
                vexcPath = argv[i];
            }
        }
        if (!vexcPath || !outPath) {
            vex_diag_emit_raw(VEX_DIAG_NOTE, nullptr, 0u, 0u, "usage: vexc obj <file.vexc> -o <out.o> [--load=<dep.vexc>] [-L <dir>]\n");
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        bool ok = vex_macho_emit_obj_file_ex(vexcPath, outPath, untrusted,
                                             extras, extraCount, searchDirs, searchDirCount);
        VexCompilerArena_destroy(&arena);
        return ok ? 0 : 1;
    }

    if (strcmp(cmd, "vm") == 0) {
        string vexcPath = nullptr;
        uint64_t enabledCaps = VEX_CAP_ALL;
        bool useJit = true;
        bool jitStats = false;
        bool untrusted = false;
        bool requireSigned = false;
        const char *trustKeys[16];
        const char *extras[32];
        const char *searchDirs[32];
        uint32_t trustKeyCount = 0u;
        uint32_t extraCount = 0u;
        uint32_t searchDirCount = 0u;
        int32_t appArgStart = argc;
        for (int i = 2; i < argc; i++) {
            if (strcmp(argv[i], "--") == 0) {
                appArgStart = i + 1;
                break;
            }
            if (strncmp(argv[i], "--caps=", 7) == 0) {
                enabledCaps = vex_vm_parse_caps(argv[i] + 7);
            } else if (strcmp(argv[i], "--caps") == 0 && i + 1 < argc) {
                enabledCaps = vex_vm_parse_caps(argv[++i]);
            } else if (strcmp(argv[i], "--jit") == 0) {
                useJit = true;
            } else if (strcmp(argv[i], "--interp") == 0) {
                useJit = false;
            } else if (strcmp(argv[i], "--jit-stats") == 0) {
                jitStats = true;
            } else if (strcmp(argv[i], "--untrusted") == 0) {
                untrusted = true;
            } else if (strcmp(argv[i], "--require-signed") == 0) {
                requireSigned = true;
            } else if (strncmp(argv[i], "--trust-key=", 12) == 0 && trustKeyCount < 16u) {
                trustKeys[trustKeyCount++] = argv[i] + 12;
            } else if (strcmp(argv[i], "--trust-key") == 0 && i + 1 < argc && trustKeyCount < 16u) {
                trustKeys[trustKeyCount++] = argv[++i];
            } else if (strncmp(argv[i], "--load=", 7) == 0 && extraCount < 32u) {
                extras[extraCount++] = argv[i] + 7;
            } else if (strcmp(argv[i], "-L") == 0 && i + 1 < argc && searchDirCount < 32u) {
                searchDirs[searchDirCount++] = argv[++i];
            } else if (!vexcPath) {
                vexcPath = argv[i];
            }
        }
        if (!vexcPath) {
            VexCli_printUsage();
            VexCompilerArena_destroy(&arena);
            return 1;
        }
        int32_t appArgc = (appArgStart < argc) ? (int32_t) (argc - appArgStart) : 0;
        char **appArgv = (appArgc > 0) ? (argv + appArgStart) : nullptr;
        vex_vm_set_source_compiler(VexCli_compileSourceAdapter,
                                   VexCli_compileFileAdapter,
                                   VexCli_freeBytesAdapter);
        int32_t rc = vex_vm_run_file_secure(vexcPath, enabledCaps, useJit, jitStats,
                                            untrusted, requireSigned, trustKeys, trustKeyCount,
                                            extras, extraCount, searchDirs, searchDirCount,
                                            appArgc, appArgv);
        VexCompilerArena_destroy(&arena);
        return (i32) rc;
    }

    if (strcmp(cmd, "check") != 0 && strcmp(cmd, "compile") != 0 &&
        strcmp(cmd, "emit") != 0 && strcmp(cmd, "build") != 0 &&
        strcmp(cmd, "run") != 0 && strcmp(cmd, "footprint") != 0 &&
        strcmp(cmd, "test") != 0) {
        vex_err_cli_unknown_command(cmd);
        VexCli_printUsage();
        VexCompilerArena_destroy(&arena);
        return 1;
    }

    string outArg = nullptr;
    string emitDir = nullptr;
    string objDir = nullptr;
    string vexHome = VexCli_detectVexHome(&arena);
    string runtimeDir = VexCli_fileExists("language/runtime/vex_runtime.h")
                            ? "language/runtime"
                            : (VexCli_fileExists("../language/runtime/vex_runtime.h")
                               ? "../language/runtime" : "runtime");
    if (vexHome) {
        char rtCand[PATH_MAX];
        snprintf(rtCand, sizeof(rtCand), "%s/language/runtime/vex_runtime.h", vexHome);
        if (VexCli_fileExists(rtCand)) {
            char rtDirBuf[PATH_MAX];
            snprintf(rtDirBuf, sizeof(rtDirBuf), "%s/language/runtime", vexHome);
            runtimeDir = VexCli_dupStr(&arena, rtDirBuf);
        } else {
            snprintf(rtCand, sizeof(rtCand), "%s/runtime/vex_runtime.h", vexHome);
            if (VexCli_fileExists(rtCand)) {
                char rtDirBuf[PATH_MAX];
                snprintf(rtDirBuf, sizeof(rtDirBuf), "%s/runtime", vexHome);
                runtimeDir = VexCli_dupStr(&arena, rtDirBuf);
            }
        }
    }
    bool isDebug = false;
    bool isSanitize = false;
    bool isLib = false;
    bool isDylib = false;
    bool isSoftwareOnly = false;
    bool isForceVulkan = false;
    bool isForceMetal = false;
    bool showSubstrate = (strcmp(cmd, "footprint") == 0);
    bool stripDocs = false;
    bool isNative = false;
    bool testUseJit = true;
    bool isJson = false;
    string jsonOutPath = nullptr;
    VexCliJsonDiagBag jsonBag;
    memset(&jsonBag, 0, sizeof(jsonBag));
    jsonBag.arena = &arena;

    VexStrVec stdlibDirs;
    VexStrVec incDirs;
    VexStrVec ccFiles;
    VexStrVec linkLibs;
    VexStrVec frameworks;
    VexStrVec dynLibs;
    VexStrVec dynDirs;
    VexStrVec inputPaths;
    memset(&stdlibDirs, 0, sizeof(VexStrVec));
    memset(&incDirs, 0, sizeof(VexStrVec));
    memset(&ccFiles, 0, sizeof(VexStrVec));
    memset(&linkLibs, 0, sizeof(VexStrVec));
    memset(&frameworks, 0, sizeof(VexStrVec));
    memset(&dynLibs, 0, sizeof(VexStrVec));
    memset(&dynDirs, 0, sizeof(VexStrVec));
    memset(&inputPaths, 0, sizeof(VexStrVec));

    bool stopOpts = false;
    for (i32 i = 2; i < argc; i++) {
        string arg = argv[i];
        if (!stopOpts && strcmp(arg, "--") == 0) {
            stopOpts = true;
            continue;
        }
        if (!stopOpts && arg[0] == '-') {
            if (strcmp(arg, "-o") == 0) {
                if (i + 1 >= argc) { vex_err_cli_missing_argument_after(); VexCompilerArena_destroy(&arena); return 1; }
                outArg = argv[++i];
            } else if (strcmp(arg, "--emit-dir") == 0) {
                if (i + 1 >= argc) { vex_err_cli_missing_argument_after_emit_dir(); VexCompilerArena_destroy(&arena); return 1; }
                emitDir = argv[++i];
            } else if (strcmp(arg, "--obj-dir") == 0) {
                if (i + 1 >= argc) { vex_err_cli_missing_argument_after_obj_dir(); VexCompilerArena_destroy(&arena); return 1; }
                objDir = argv[++i];
            } else if (strcmp(arg, "--runtime-dir") == 0) {
                if (i + 1 >= argc) { vex_err_cli_missing_argument_after_runtime_dir(); VexCompilerArena_destroy(&arena); return 1; }
                runtimeDir = argv[++i];
            } else if (strcmp(arg, "-I") == 0) {
                if (i + 1 >= argc) { vex_err_cli_missing_argument_after_none(); VexCompilerArena_destroy(&arena); return 1; }
                VexStrVec_push(&arena, &incDirs, argv[++i]);
            } else if (strcmp(arg, "-L") == 0) {
                if (i + 1 >= argc) { vex_err_cli_missing_argument_after_2(); VexCompilerArena_destroy(&arena); return 1; }
                VexStrVec_push(&arena, &stdlibDirs, argv[++i]);
            } else if (strcmp(arg, "--cc-file") == 0) {
                if (i + 1 >= argc) { vex_err_cli_missing_argument_after_cc_file(); VexCompilerArena_destroy(&arena); return 1; }
                VexStrVec_push(&arena, &ccFiles, argv[++i]);
            } else if (strcmp(arg, "-l") == 0) {
                if (i + 1 >= argc || !VexCli_isSafeFlagValue(argv[i + 1])) {
                    vex_err_cli_invalid_missing_library_name_after();
                    VexCompilerArena_destroy(&arena);
                    return 1;
                }
                VexStrVec_push(&arena, &linkLibs, argv[++i]);
            } else if (strcmp(arg, "-framework") == 0) {
                if (i + 1 >= argc || !VexCli_isSafeFlagValue(argv[i + 1])) {
                    vex_err_cli_invalid_missing_framework_name_after();
                    VexCompilerArena_destroy(&arena);
                    return 1;
                }
                VexStrVec_push(&arena, &frameworks, argv[++i]);
            } else if (strcmp(arg, "--debug") == 0) {
                isDebug = true;
            } else if (strcmp(arg, "--sanitize") == 0) {
                isSanitize = true;
            } else if (strcmp(arg, "--lib") == 0) {
                isLib = true;
            } else if (strcmp(arg, "--dylib") == 0 || strcmp(arg, "--shared") == 0) {
                isDylib = true;
            } else if (strcmp(arg, "--software-only") == 0) {
                isSoftwareOnly = true;
            } else if (strcmp(arg, "--vulkan") == 0) {
                isForceVulkan = true;
                isForceMetal = false;
            } else if (strcmp(arg, "--metal") == 0) {
                isForceMetal = true;
                isForceVulkan = false;
            } else if (strcmp(arg, "--substrate") == 0) {
                showSubstrate = true;
            } else if (strcmp(arg, "--strip-docs") == 0) {
                stripDocs = true;
            } else if (strcmp(arg, "--native") == 0) {
                isNative = true;
            } else if (strcmp(arg, "--jit") == 0) {
                testUseJit = true;
            } else if (strcmp(arg, "--interp") == 0) {
                testUseJit = false;
            } else if (strcmp(arg, "--target") == 0) {
                if (i + 1 >= argc) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: missing target name after '--target'\n");
                    VexCompilerArena_destroy(&arena);
                    return 1;
                }
                VexTarget parsedTarget = VEX_TARGET_HOST;
                if (!Annotation_parseTarget(argv[++i], &parsedTarget)) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: unknown target '%s' (expected macos-arm64, macos-x86_64, linux-arm64, linux-x86_64, windows-arm64, windows-x86_64)\n", argv[i]);
                    VexCompilerArena_destroy(&arena);
                    return 1;
                }
                Annotation_setTarget(parsedTarget);
            } else if (strncmp(arg, "--target=", 9) == 0) {
                VexTarget parsedTarget = VEX_TARGET_HOST;
                if (!Annotation_parseTarget(arg + 9, &parsedTarget)) {
                    vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: unknown target '%s' (expected macos-arm64, macos-x86_64, linux-arm64, linux-x86_64, windows-arm64, windows-x86_64)\n", arg + 9);
                    VexCompilerArena_destroy(&arena);
                    return 1;
                }
                Annotation_setTarget(parsedTarget);
            } else if (strcmp(arg, "--strict") == 0 || strcmp(arg, "-Werror") == 0) {
                vex_check_set_strict(true);
            } else if (strcmp(arg, "--json") == 0) {
                isJson = true;
                vex_diag_set_sink(VexCli_jsonDiagSink, &jsonBag);
            } else {
                vex_err_cli_unknown_option(arg);
                VexCompilerArena_destroy(&arena);
                return 1;
            }
        } else {
            VexStrVec_push(&arena, &inputPaths, arg);
        }
    }

    if (vexHome) {
        if (!VexStrVec_contains(&stdlibDirs, vexHome)) {
            VexStrVec_push(&arena, &stdlibDirs, vexHome);
        }
        char volDir[PATH_MAX];
        snprintf(volDir, sizeof(volDir), "%s/volatile", vexHome);
        char volProbe[PATH_MAX];
        snprintf(volProbe, sizeof(volProbe), "%s/volatile/manifest.vex", vexHome);
        if (VexCli_fileExists(volProbe)) {
            string volDup = VexCli_dupStr(&arena, volDir);
            if (!VexStrVec_contains(&stdlibDirs, volDup)) {
                VexStrVec_push(&arena, &stdlibDirs, volDup);
            }
        }
        char libCoreInc[PATH_MAX];
        snprintf(libCoreInc, sizeof(libCoreInc), "%s/library/core", vexHome);
        char libCoreProbe[PATH_MAX];
        snprintf(libCoreProbe, sizeof(libCoreProbe), "%s/library/core/lang/Console.vex", vexHome);
        if (VexCli_fileExists(libCoreProbe)) {
            string libCoreIncDup = VexCli_dupStr(&arena, libCoreInc);
            if (!VexStrVec_contains(&incDirs, libCoreIncDup)) {
                VexStrVec_push(&arena, &incDirs, libCoreIncDup);
            }
        } else {
            char coreInc[PATH_MAX];
            snprintf(coreInc, sizeof(coreInc), "%s/core", vexHome);
            char coreProbe[PATH_MAX];
            snprintf(coreProbe, sizeof(coreProbe), "%s/core/lang/Console.vex", vexHome);
            if (VexCli_fileExists(coreProbe)) {
                string coreIncDup = VexCli_dupStr(&arena, coreInc);
                if (!VexStrVec_contains(&incDirs, coreIncDup)) {
                    VexStrVec_push(&arena, &incDirs, coreIncDup);
                }
            }
        }
    }
    if (stdlibDirs.count == 0u) {
        string defStdlib = "library/core";
        if (VexCli_fileExists("library/core/lang/Console.vex")) {
            defStdlib = ".";
        } else if (VexCli_fileExists("../library/core/lang/Console.vex")) {
            defStdlib = "..";
        } else if (VexCli_fileExists("core/lang/Console.vex")) {
            defStdlib = ".";
        } else if (VexCli_fileExists("../core/lang/Console.vex")) {
            defStdlib = "..";
        } else if (VexCli_fileExists("language/vex/lang/Console.vex")) {
            defStdlib = "language/vex";
        }
        VexStrVec_push(&arena, &stdlibDirs, defStdlib);
    }

    if (inputPaths.count == 0u) {
        VexCli_printUsage();
        VexCompilerArena_destroy(&arena);
        return 1;
    }

    VexFile *files = nullptr;
    bytes fileCount = 0u;
    bytes fileCap = 0u;
    VexCliVexcTable vexcTab;
    memset(&vexcTab, 0, sizeof(VexCliVexcTable));
    bool ok = true;

    for (bytes idx = 0u; idx < inputPaths.count && ok; idx++) {
        string path = inputPaths.items[idx];
        if (VexCli_endsWith(path, ".vexc")) {
            VexStr emptyAlias;
            memset(&emptyAlias, 0, sizeof(VexStr));
            if (!VexCli_loadVexcUnit(&arena, &vexcTab, &files, &fileCount, &fileCap,
                                     &stdlibDirs, path, emptyAlias, false, nullptr)) {
                ok = false;
            }
            continue;
        }
        bytes srcLen = 0u;
        char *src = VexCli_readFile(&arena, path, &srcLen);
        if (!src) {
            vex_err_cli_cannot_open(path);
            ok = false;
            break;
        }
        VexTokenList toks;
        if (!vex_lex_all(&arena, src, srcLen, path, &toks)) {
            ok = false;
            break;
        }
        if (fileCount == fileCap) {
            bytes next = fileCap > 0u ? fileCap * 2u : 32u;
            files = (VexFile*) VexCompilerArena_grow(
                &arena, files, fileCap * sizeof(VexFile), next * sizeof(VexFile));
            fileCap = next;
        }
        if (!vex_parse_file(&arena, &toks, path, src, &files[fileCount])) {
            ok = false;
            break;
        }
        bytes parsedIdx = fileCount;
        fileCount = fileCount + 1u;

        for (bytes nIdx = 0u; nIdx < files[parsedIdx].nestedClassCount; nIdx++) {
            if (fileCount == fileCap) {
                bytes next = fileCap > 0u ? fileCap * 2u : 32u;
                files = (VexFile*) VexCompilerArena_grow(
                    &arena, files, fileCap * sizeof(VexFile), next * sizeof(VexFile));
                fileCap = next;
            }
            files[fileCount] = files[parsedIdx].nestedClasses[nIdx];
            fileCount = fileCount + 1u;
        }

        bytes impTotal = files[parsedIdx].importCount;
        for (bytes impIdx = 0u; impIdx < impTotal; impIdx++) {
            VexImport imp = files[parsedIdx].imports[impIdx];
            if (imp.isExtern) {
                if (imp.isVexc) {
                    string resolvedVexc = nullptr;
                    if (VexCli_resolveVexcPath(&arena, path, &stdlibDirs, imp.path, &resolvedVexc)) {
                        VexStr loadedCls;
                        memset(&loadedCls, 0, sizeof(VexStr));
                        if (VexCli_loadVexcUnit(&arena, &vexcTab, &files, &fileCount, &fileCap,
                                                &stdlibDirs, resolvedVexc, imp.externAlias, false, &loadedCls)) {
                            files[parsedIdx].imports[impIdx].resolvedClassName = loadedCls;
                        } else {
                            ok = false;
                        }
                    } else {
                        vex_diag_emit_raw(VEX_DIAG_ERR, path, (u32)(imp.line), 1u, "%s:%u:1: error: [VEXC]: cannot resolve .vexc import '%.*s'\n",
                                path, (u32)(imp.line), (i32) imp.path.len, imp.path.data);
                        ok = false;
                    }
                } else if (VexCli_strEndsWithC(imp.path, ".dylib") || VexCli_strEndsWithC(imp.path, ".so")) {
                    string resolvedDyn = nullptr;
                    if (!VexCli_resolveVexcPath(&arena, path, &stdlibDirs, imp.path, &resolvedDyn)) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, path, (u32)(imp.line), 1u, "%s:%u:1: error: [DYLIB]: cannot resolve dynamic extern '%.*s'\n",
                                path, (u32)(imp.line), (i32) imp.path.len, imp.path.data);
                        ok = false;
                    } else {
                        if (!VexStrVec_contains(&dynLibs, resolvedDyn)) {
                            VexStrVec_push(&arena, &dynLibs, resolvedDyn);
                        }
                        string slash = strrchr(resolvedDyn, '/');
                        if (slash) {
                            bytes dlen = (bytes) (slash - resolvedDyn);
                            char *dbuf = (char *) VexCompilerArena_alloc(&arena, dlen + 1u);
                            memcpy(dbuf, resolvedDyn, dlen);
                            dbuf[dlen] = '\0';
                            if (!VexStrVec_contains(&dynDirs, dbuf)) {
                                VexStrVec_push(&arena, &dynDirs, dbuf);
                            }
                        }
                        string dot = strrchr(resolvedDyn, '.');
                        if (dot) {
                            bytes stemLen = (bytes) (dot - resolvedDyn);
                            char *vexcCand = (char *) VexCompilerArena_alloc(&arena, stemLen + 6u);
                            memcpy(vexcCand, resolvedDyn, stemLen);
                            memcpy(vexcCand + stemLen, ".vexc", 6u);
                            if (VexCli_fileExists(vexcCand)) {
                                VexStr loadedCls;
                                memset(&loadedCls, 0, sizeof(VexStr));
                                files[parsedIdx].imports[impIdx].isVexc = true;
                                if (VexCli_loadVexcUnit(&arena, &vexcTab, &files, &fileCount, &fileCap,
                                                        &stdlibDirs, vexcCand, imp.externAlias, true, &loadedCls)) {
                                    files[parsedIdx].imports[impIdx].resolvedClassName = loadedCls;
                                } else {
                                    ok = false;
                                }
                            }
                        }
                    }
                } else if (VexCli_strEndsWithC(imp.path, ".rs")) {
                    string resolvedRs = nullptr;
                    if (!VexCli_resolveVexcPath(&arena, path, &stdlibDirs, imp.path, &resolvedRs)) {
                        vex_diag_emit_raw(VEX_DIAG_ERR, path, (u32)(imp.line), 1u, "%s:%u:1: error: [RUSTC]: cannot resolve Rust extern '%.*s'\n",
                                path, (u32)(imp.line), (i32) imp.path.len, imp.path.data);
                        ok = false;
                    } else {
                        string rustOutDir = objDir ? objDir : "build/obj";
                        VexCli_mkdirRecursive(rustOutDir);
                        string base = strrchr(resolvedRs, '/');
                        base = base ? (base + 1) : resolvedRs;
                        string dot = strrchr(base, '.');
                        bytes stemLen = dot ? (bytes) (dot - base) : strlen(base);
                        char outDynBuf[1024];
                        snprintf(outDynBuf, sizeof(outDynBuf), "%s/libvex_rs_%.*s.dylib",
                                 rustOutDir, (i32) stemLen, base);
                        string outDyn = VexCli_dupStr(&arena, outDynBuf);
                        string rustcBin = "rustc";
                        if (VexCli_fileExists("/opt/homebrew/bin/rustc")) {
                            rustcBin = "/opt/homebrew/bin/rustc";
                        } else if (VexCli_fileExists("/usr/local/bin/rustc")) {
                            rustcBin = "/usr/local/bin/rustc";
                        }
                        char *const rsArgs[] = {
                            (char *) rustcBin, "--crate-type=cdylib", "-C", "opt-level=2",
                            (char *) resolvedRs, "-o", (char *) outDyn, nullptr
                        };
                        i32 rsRc = VexCli_execExact(rsArgs);
                        if (rsRc != 0) {
                            vex_diag_emit_raw(VEX_DIAG_ERR, path, (u32)(imp.line), 1u, "%s:%u:1: error: [RUSTC]: failed to compile Rust cdylib '%s' (exit %d)\n",
                                    path, (u32)(imp.line), resolvedRs, (i32) rsRc);
                            ok = false;
                        } else {
                            if (!VexStrVec_contains(&dynLibs, outDyn)) {
                                VexStrVec_push(&arena, &dynLibs, outDyn);
                            }
                            if (!VexStrVec_contains(&dynDirs, rustOutDir)) {
                                VexStrVec_push(&arena, &dynDirs, rustOutDir);
                            }
                        }
                    }
                } else if (VexCli_strEndsWithC(imp.path, ".framework")) {
                    bytes flen = imp.path.len - 10u;
                    string fstart = imp.path.data;
                    for (bytes fi2 = 0u; fi2 < flen; fi2++) {
                        if (imp.path.data[fi2] == '/') {
                            fstart = imp.path.data + fi2 + 1u;
                        }
                    }
                    bytes nameLen = (bytes) ((imp.path.data + flen) - fstart);
                    if (nameLen > 0u) {
                        char *fbuf = (char *) VexCompilerArena_alloc(&arena, nameLen + 1u);
                        memcpy(fbuf, fstart, nameLen);
                        fbuf[nameLen] = '\0';
                        if (!VexStrVec_contains(&frameworks, fbuf)) {
                            VexStrVec_push(&arena, &frameworks, fbuf);
                        }
                    }
                }
                continue;
            }
            if (VexCli_isBuiltinSkip(imp.className)) {
                continue;
            }
            bool alreadyLoaded = false;
            for (bytes k = 0u; k < fileCount; k++) {
                if (VexStr_equals(files[k].className, imp.className)) {
                    alreadyLoaded = true;
                    break;
                }
            }
            if (alreadyLoaded) {
                continue;
            }
            string resolved = nullptr;
            if (VexCli_resolveImportPath(&arena, path, &stdlibDirs, imp, &resolved)) {
                if (!VexStrVec_contains(&inputPaths, resolved)) {
                    VexStrVec_push(&arena, &inputPaths, resolved);
                }
            } else {
                vex_err_import_cannot_resolve_import(path, (u32)(imp.line), VexStr_fromParts(imp.path.data, (bytes)((i32) imp.path.len)));
                ok = false;
            }
        }
    }

    bytes userFileCount = fileCount;
    if (ok) {
        static readonly string preludeNames[] = {
            "Primitive", "AnnotationTarget", "AnnotationRetention", "AnnotationCategory", "Annotation", "Array", "Atomic", "Coexist", "Final", "Future",
            "Lazy", "Mail", "Maybe", "Paged", "Probable", "Reactive", "Secure", "Sync", "Transient", "Try", "Virtual",
            "Vec2", "Vec3", "Vec4", "Mat2", "Mat3", "Mat4", "Rect",
        };
        bytes preludeCount = sizeof(preludeNames) / sizeof(preludeNames[0]);
        string primDir = nullptr;
        for (bytes s = 0u; s < stdlibDirs.count && !primDir; s++) {
            string base = stdlibDirs.items[s];
            bytes blen = strlen(base);
            char *p0 = (char*) VexCompilerArena_alloc(&arena, blen + 40u);
            snprintf(p0, blen + 40u, "%s/library/core/primitive/Primitive.vex", base);
            if (VexCli_fileExists(p0)) {
                char *d0 = (char*) VexCompilerArena_alloc(&arena, blen + 26u);
                snprintf(d0, blen + 26u, "%s/library/core/primitive", base);
                primDir = d0;
                break;
            }
            char *p1 = (char*) VexCompilerArena_alloc(&arena, blen + 32u);
            snprintf(p1, blen + 32u, "%s/core/primitive/Primitive.vex", base);
            if (VexCli_fileExists(p1)) {
                char *d1 = (char*) VexCompilerArena_alloc(&arena, blen + 18u);
                snprintf(d1, blen + 18u, "%s/core/primitive", base);
                primDir = d1;
                break;
            }
            char *p2 = (char*) VexCompilerArena_alloc(&arena, blen + 28u);
            snprintf(p2, blen + 28u, "%s/primitive/Primitive.vex", base);
            if (VexCli_fileExists(p2)) {
                char *d2 = (char*) VexCompilerArena_alloc(&arena, blen + 14u);
                snprintf(d2, blen + 14u, "%s/primitive", base);
                primDir = d2;
                break;
            }
        }
        if (primDir) {
            bytes dlen = strlen(primDir);
            for (bytes pi = 0u; pi < preludeCount && ok; pi++) {
                string cname = preludeNames[pi];
                bool alreadyLoaded = false;
                for (bytes k = 0u; k < fileCount; k++) {
                    if (VexStr_equalsC(files[k].className, cname)) {
                        alreadyLoaded = true;
                        break;
                    }
                }
                if (alreadyLoaded) {
                    continue;
                }
                bytes plen = dlen + strlen(cname) + 8u;
                char *ppath = (char*) VexCompilerArena_alloc(&arena, plen);
                snprintf(ppath, plen, "%s/%s.vex", primDir, cname);
                if (!VexCli_fileExists(ppath)) {
                    continue;
                }
                bytes srcLen = 0u;
                char *src = VexCli_readFile(&arena, ppath, &srcLen);
                if (!src) {
                    continue;
                }
                VexTokenList toks;
                if (!vex_lex_all(&arena, src, srcLen, ppath, &toks)) {
                    ok = false;
                    break;
                }
                if (fileCount == fileCap) {
                    bytes next = fileCap > 0u ? fileCap * 2u : 32u;
                    files = (VexFile*) VexCompilerArena_grow(
                        &arena, files, fileCap * sizeof(VexFile), next * sizeof(VexFile));
                    fileCap = next;
                }
                if (!vex_parse_file(&arena, &toks, ppath, src, &files[fileCount])) {
                    ok = false;
                    break;
                }
                bytes parsedIdx = fileCount;
                fileCount = fileCount + 1u;
                for (bytes nIdx = 0u; nIdx < files[parsedIdx].nestedClassCount; nIdx++) {
                    if (fileCount == fileCap) {
                        bytes next = fileCap > 0u ? fileCap * 2u : 32u;
                        files = (VexFile*) VexCompilerArena_grow(
                            &arena, files, fileCap * sizeof(VexFile), next * sizeof(VexFile));
                        fileCap = next;
                    }
                    files[fileCount] = files[parsedIdx].nestedClasses[nIdx];
                    fileCount = fileCount + 1u;
                }
            }
            bool frameLoaded = false;
            for (bytes k = 0u; k < fileCount; k++) {
                if (VexStr_equalsC(files[k].className, "StackFrame")) {
                    frameLoaded = true;
                    break;
                }
            }
            if (!frameLoaded && ok) {
                bytes fplen = dlen + 32u;
                char *fpath = (char*) VexCompilerArena_alloc(&arena, fplen);
                snprintf(fpath, fplen, "%s/../error/StackFrame.vex", primDir);
                if (VexCli_fileExists(fpath)) {
                    bytes fsrcLen = 0u;
                    char *fsrc = VexCli_readFile(&arena, fpath, &fsrcLen);
                    if (fsrc) {
                        VexTokenList ftoks;
                        if (vex_lex_all(&arena, fsrc, fsrcLen, fpath, &ftoks)) {
                            if (fileCount == fileCap) {
                                bytes next = fileCap > 0u ? fileCap * 2u : 32u;
                                files = (VexFile*) VexCompilerArena_grow(
                                    &arena, files, fileCap * sizeof(VexFile), next * sizeof(VexFile));
                                fileCap = next;
                            }
                            if (vex_parse_file(&arena, &ftoks, fpath, fsrc, &files[fileCount])) {
                                fileCount = fileCount + 1u;
                            }
                        }
                    }
                }
            }
            bool errorLoaded = false;
            for (bytes k = 0u; k < fileCount; k++) {
                if (VexStr_equalsC(files[k].className, "Error")) {
                    errorLoaded = true;
                    break;
                }
            }
            if (!errorLoaded && ok) {
                bytes eplen = dlen + 24u;
                char *epath = (char*) VexCompilerArena_alloc(&arena, eplen);
                snprintf(epath, eplen, "%s/../error/Error.vex", primDir);
                if (VexCli_fileExists(epath)) {
                    bytes esrcLen = 0u;
                    char *esrc = VexCli_readFile(&arena, epath, &esrcLen);
                    if (esrc) {
                        VexTokenList etoks;
                        if (vex_lex_all(&arena, esrc, esrcLen, epath, &etoks)) {
                            if (fileCount == fileCap) {
                                bytes next = fileCap > 0u ? fileCap * 2u : 32u;
                                files = (VexFile*) VexCompilerArena_grow(
                                    &arena, files, fileCap * sizeof(VexFile), next * sizeof(VexFile));
                                fileCap = next;
                            }
                            if (vex_parse_file(&arena, &etoks, epath, esrc, &files[fileCount])) {
                                fileCount = fileCount + 1u;
                            }
                        }
                    }
                }
            }
        }
    }

    VexOverseer overseer;
    memset(&overseer, 0, sizeof(VexOverseer));
    if (ok) {
        ok = vex_overseer_run(&overseer, &arena, files, fileCount, isLib || isDylib);
    }

    VexMirProgram mir;
    memset(&mir, 0, sizeof(VexMirProgram));
    bool overseerOk = ok;
    if (ok) {
        bool docOk = vex_doctor_check(&overseer, &mir);
        bool chkOk = vex_check_program(&overseer, &arena, files, fileCount);
        ok = docOk && chkOk;
    }

    if ((ok || (overseerOk && strcmp(cmd, "footprint") == 0)) && showSubstrate) {
        SubstrateReport subRep;
        if (Substrate_analyze(&subRep, &arena, &overseer)) {
            Substrate_printReport(&subRep, stdout);
        }
    }

    if (ok && strcmp(cmd, "footprint") == 0) {
    } else if (ok && strcmp(cmd, "check") == 0) {
        if (!isJson) {
            printf("vexc: checked %zu file(s) -- OK\n", fileCount);
        }
    } else if (ok && strcmp(cmd, "test") == 0) {
        char tmpDir[256];
        snprintf(tmpDir, sizeof(tmpDir), "/tmp/vex_test_%d", (int) getpid());
        (discard) mkdir(tmpDir, 0700);
        bool prevTests = vex_compactor_set_include_tests(true);
        const char **depPaths = (const char **) VexCompilerArena_alloc(&arena, (fileCount + 1u) * sizeof(const char *));
        u32 depCount = 0u;
        char entryVexc[512];
        snprintf(entryVexc, sizeof(entryVexc), "%s/entry.vexc", tmpDir);
        VexCompUnit entryUnit;
        bool packedOk = vex_compactor_pack_file(&arena, &overseer, &mir, &files[0], &entryUnit) &&
                        vex_compactor_write_file(&arena, &entryUnit, entryVexc);
        for (bytes fi = 1u; packedOk && fi < fileCount; fi++) {
            if (fi >= userFileCount) {
                VexStr cn = files[fi].className;
                bool isNeededPrim = VexStr_equalsC(cn, "Vec2") || VexStr_equalsC(cn, "Vec3") ||
                                    VexStr_equalsC(cn, "Vec4") || VexStr_equalsC(cn, "Mat2") ||
                                    VexStr_equalsC(cn, "Mat3") || VexStr_equalsC(cn, "Mat4") ||
                                    VexStr_equalsC(cn, "Rect") || VexStr_equalsC(cn, "Error") ||
                                    VexStr_equalsC(cn, "StackFrame");
                if (!isNeededPrim) {
                    continue;
                }
            }
            if (files[fi].isFromVexc || files[fi].className.len == 0u) {
                continue;
            }
            char depBuf[512];
            snprintf(depBuf, sizeof(depBuf), "%s/dep_%zu.vexc", tmpDir, (size_t) fi);
            VexCompUnit depUnit;
            if (vex_compactor_pack_file(&arena, &overseer, &mir, &files[fi], &depUnit) &&
                vex_compactor_write_file(&arena, &depUnit, depBuf)) {
                bytes dl = strlen(depBuf);
                char *dc = (char *) VexCompilerArena_alloc(&arena, dl + 1u);
                memcpy(dc, depBuf, dl + 1u);
                depPaths[depCount] = dc;
                depCount = depCount + 1u;
            }
        }
        (discard) vex_compactor_set_include_tests(prevTests);
        if (!packedOk) {
            ok = false;
        } else {
            vex_vm_set_source_compiler(VexCli_compileSourceAdapter,
                                       VexCli_compileFileAdapter,
                                       VexCli_freeBytesAdapter);
            u64 allCaps = vex_vm_parse_caps("all");
            u32 testCount = 0u;
            u32 passCount = 0u;
            u32 failCount = 0u;
            for (bytes m = 0u; m < files[0].methodCount; m++) {
                readonly VexMethod *tm = &files[0].methods[m];
                if (!(*tm).isTest) {
                    continue;
                }
                char symName[48];
                snprintf(symName, sizeof(symName), "__vex_test_%u", testCount);
                i32 rc = vex_vm_run_method_opts(entryVexc, symName, allCaps, testUseJit,
                                                depPaths, depCount, nullptr, 0u);
                if (rc == 0) {
                    passCount = passCount + 1u;
                    if (!isJson) {
                        if ((*tm).testLabel.len > 0u) {
                            printf("[PASS] #test(%.*s) (line %u)\n",
                                   (int) (*tm).testLabel.len, (*tm).testLabel.data, (unsigned int) (*tm).line);
                        } else {
                            printf("[PASS] #test #%u (line %u)\n",
                                   (unsigned int) (testCount + 1u), (unsigned int) (*tm).line);
                        }
                    }
                } else {
                    failCount = failCount + 1u;
                    if (!isJson) {
                        if ((*tm).testLabel.len > 0u) {
                            printf("[FAIL] #test(%.*s) (line %u) exit=%d\n",
                                   (int) (*tm).testLabel.len, (*tm).testLabel.data,
                                   (unsigned int) (*tm).line, (int) rc);
                        } else {
                            printf("[FAIL] #test #%u (line %u) exit=%d\n",
                                   (unsigned int) (testCount + 1u), (unsigned int) (*tm).line, (int) rc);
                        }
                    }
                }
                testCount = testCount + 1u;
            }
            if (!isJson) {
                printf("vexc test: %u/%u passed (%s)\n",
                       (unsigned int) passCount, (unsigned int) testCount,
                       testUseJit ? "jit" : "interp");
            }
            ok = (failCount == 0u);
        }
        (discard) unlink(entryVexc);
        for (u32 di = 0u; di < depCount; di++) {
            (discard) unlink(depPaths[di]);
        }
        (discard) rmdir(tmpDir);
    } else if (ok && strcmp(cmd, "compile") == 0) {
        VexCompUnit unit;
        ok = vex_compactor_pack_file(&arena, &overseer, &mir, &files[0], &unit);
        if (ok) {
            if (stripDocs) {
                unit.flags = unit.flags & (~(u32) VEX_CUNIT_HAS_DOCS);
            }
            VexStr stem = files[0].className;
            if (stem.len == 0u) {
                stem = files[0].packageName;
                for (bytes k = stem.len; k > 0u; k--) {
                    if (stem.data[k - 1u] == '.') {
                        stem.data = stem.data + k;
                        stem.len = stem.len - k;
                        break;
                    }
                }
                if (stem.len == 0u) {
                    stem = VexStr_fromC("document");
                }
            }
            char defOut[512];
            string dst = outArg;
            if (!dst) {
                snprintf(defOut, sizeof(defOut), "%.*s.vexc",
                         (i32) stem.len, stem.data);
                dst = defOut;
            }
            ok = vex_compactor_write_file(&arena, &unit, dst);
            if (ok) {
                jsonOutPath = dst;
                if (!isJson) {
                    VexStr disp = unit.className.len > 0u ? unit.className : stem;
                    printf("vexc: compacted '%.*s' (%u names, %u methods) to '%s'\n",
                           (i32) disp.len, disp.data,
                           unit.nameCount, unit.methodCount, dst);
                }
            }
        }
    } else if (ok && (strcmp(cmd, "emit") == 0 || strcmp(cmd, "build") == 0 || strcmp(cmd, "run") == 0)) {
        (discard) isNative;
        (discard) isDebug;
        (discard) isSanitize;
        (discard) isForceVulkan;
        (discard) isForceMetal;
        (discard) runtimeDir;
        (discard) incDirs;
        (discard) ccFiles;
        string defaultBin = isDylib
                                ? "build/libvex.dylib"
                                : (isLib ? "build/libvex.a" : "build/vex_out");
        string bin = outArg ? outArg : defaultBin;
        string oDir = (strcmp(cmd, "emit") == 0)
                          ? (outArg ? outArg : (emitDir ? emitDir : "build/obj/native_arm64"))
                          : (objDir ? objDir : "build/obj/native_arm64");
        VexCli_mkdirRecursive(oDir);
        if (strcmp(cmd, "emit") != 0) {
            string binSlash = strrchr(bin, '/');
            if (binSlash && binSlash > bin) {
                bytes dirLen = (bytes) (binSlash - bin);
                char *binParent = (char *) VexCompilerArena_alloc(&arena, dirLen + 1u);
                memcpy(binParent, bin, dirLen);
                binParent[dirLen] = '\0';
                VexCli_mkdirRecursive(binParent);
            }
        }
        if (ok) {
            ok = vex_emit_gpu_program(&overseer, &arena, files, fileCount, oDir, isSoftwareOnly);
        }
        char mainVexcBuf[1024];
        string mainVexc = nullptr;
        if (ok) {
            if (files[0].isFromVexc) {
                mainVexc = inputPaths.items[0];
            } else {
                VexCompUnit unit;
                snprintf(mainVexcBuf, sizeof(mainVexcBuf), "%s/native_main.vexc", oDir);
                ok = vex_compactor_pack_file(&arena, &overseer, &mir, &files[0], &unit) &&
                     vex_compactor_write_file(&arena, &unit, mainVexcBuf);
                mainVexc = VexCli_dupStr(&arena, mainVexcBuf);
            }
        }
        VexStrVec extraVec;
        memset(&extraVec, 0, sizeof(VexStrVec));
        for (bytes vi = 0u; vi < vexcTab.count; vi++) {
            if (mainVexc && strcmp(vexcTab.paths[vi], mainVexc) == 0) {
                continue;
            }
            VexStrVec_push(&arena, &extraVec, vexcTab.paths[vi]);
        }
        for (bytes fi = 1u; fi < fileCount && ok; fi++) {
            if (fi >= userFileCount) {
                VexStr cn = files[fi].className;
                bool isMathPrim = VexStr_equalsC(cn, "Vec2") || VexStr_equalsC(cn, "Vec3") ||
                                  VexStr_equalsC(cn, "Vec4") || VexStr_equalsC(cn, "Mat2") ||
                                  VexStr_equalsC(cn, "Mat3") || VexStr_equalsC(cn, "Mat4") ||
                                  VexStr_equalsC(cn, "Rect") || VexStr_equalsC(cn, "Error") ||
                                  VexStr_equalsC(cn, "StackFrame");
                if (!isMathPrim) {
                    continue;
                }
            }
            if (VexCli_isBuiltinSkip(files[fi].className) ||
                files[fi].isFromVexc ||
                (files[fi].isDocument && files[fi].className.len == 0u)) {
                continue;
            }
            VexCompUnit depUnit;
            char depVexcBuf[1024];
            snprintf(depVexcBuf, sizeof(depVexcBuf), "%s/native_dep_%zu.vexc", oDir, fi);
            if (!vex_compactor_pack_file(&arena, &overseer, &mir, &files[fi], &depUnit) ||
                !vex_compactor_write_file(&arena, &depUnit, depVexcBuf)) {
                ok = false;
                break;
            }
            VexStrVec_push(&arena, &extraVec, VexCli_dupStr(&arena, depVexcBuf));
        }
        char objPathBuf[1024];
        snprintf(objPathBuf, sizeof(objPathBuf), "%s/native_main.o", oDir);
        if (ok && strcmp(cmd, "build") == 0 && !isDylib && !isLib &&
            (Annotation_getTarget() == VEX_TARGET_APPLE_X86 ||
             Annotation_getTarget() == VEX_TARGET_LINUX_X86 ||
             Annotation_getTarget() == VEX_TARGET_WIN_X86)) {
            VexTarget tgt = Annotation_getTarget();
            const char *tgtLabel = "macos-x86_64 Mach-O";
            if (tgt == VEX_TARGET_APPLE_X86) {
                ok = vex_macho_x86_64_emit_vexc_file_ex(mainVexc, bin,
                                                        (const char *const *) extraVec.items,
                                                        (uint32_t) extraVec.count,
                                                        stdlibDirs.items, (uint32_t) stdlibDirs.count);
            } else if (tgt == VEX_TARGET_LINUX_X86) {
                tgtLabel = "linux-x86_64 ELF64";
                ok = vex_elf_x86_64_emit_vexc_file_ex(mainVexc, bin,
                                                      (const char *const *) extraVec.items,
                                                      (uint32_t) extraVec.count,
                                                      stdlibDirs.items, (uint32_t) stdlibDirs.count);
            } else {
                tgtLabel = "windows-x86_64 PE32+";
                ok = vex_pe_x86_64_emit_vexc_file_ex(mainVexc, bin,
                                                     (const char *const *) extraVec.items,
                                                     (uint32_t) extraVec.count,
                                                     stdlibDirs.items, (uint32_t) stdlibDirs.count);
            }
            if (ok) {
                jsonOutPath = bin;
                if (!isJson) {
                    printf("vexc: built '%s' (native %s, zero-clang)\n", bin, tgtLabel);
                }
            }
        } else {
            if (ok) {
                ok = vex_macho_emit_obj_file_ex(mainVexc, objPathBuf, false,
                                                (const char *const *) extraVec.items,
                                                (uint32_t) extraVec.count,
                                                stdlibDirs.items, (uint32_t) stdlibDirs.count);
            }
            if (ok && strcmp(cmd, "emit") == 0) {
                printf("vexc: emitted native ARM64 Mach-O object '%s' (%zu file(s))\n", objPathBuf, fileCount);
            } else if (ok && isLib) {
            VexStrVec arArgs;
            memset(&arArgs, 0, sizeof(VexStrVec));
            VexStrVec_push(&arena, &arArgs, "ar");
            VexStrVec_push(&arena, &arArgs, "rcs");
            VexStrVec_push(&arena, &arArgs, VexCli_safePathArg(&arena, bin));
            VexStrVec_push(&arena, &arArgs, VexCli_safePathArg(&arena, objPathBuf));
            VexStrVec_push(&arena, &arArgs, nullptr);
            if (VexCli_exec((char *const *) arArgs.items) != 0) {
                vex_err_cli_ar_archive_failed();
                ok = false;
            } else {
                printf("vexc: built archive '%s' (native arm64, zero-clang)\n", bin);
            }
        } else if (ok) {
#if defined(__APPLE__) && defined(__aarch64__)
            string sdkPath = VexCli_detectMacSdk(&arena);
            if (!sdkPath) {
                vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: native arm64 link failed: macOS SDK not found (set SDKROOT)\n");
                ok = false;
            } else {
                for (bytes fi = 0u; fi < fileCount; fi++) {
                    for (bytes ii = 0u; ii < files[fi].importCount; ii++) {
                        VexStr ic = files[fi].imports[ii].className;
                        if (VexStr_equalsC(ic, "ObjC") || VexStr_equalsC(ic, "Metal") ||
                            VexStr_equalsC(ic, "GraphicsDevice") || VexStr_equalsC(ic, "GraphicsBuffer") ||
                            VexStr_equalsC(ic, "GraphicsCompute")) {
                            VexCli_addAutoLinkLib(&arena, &linkLibs, "objc");
                            VexCli_addAutoFramework(&arena, &frameworks, "Foundation");
                            VexCli_addAutoFramework(&arena, &frameworks, "AppKit");
                            VexCli_addAutoFramework(&arena, &frameworks, "QuartzCore");
                            VexCli_addAutoFramework(&arena, &frameworks, "Metal");
                        }
                    }
                    for (bytes ei = 0u; ei < files[fi].externCount; ei++) {
                        VexStr eh = files[fi].externs[ei].header;
                        if (eh.len == 0u) {
                            continue;
                        }
                        if (VexCli_strEndsWithC(eh, ".dylib")) {
                            bytes start = 0u;
                            for (bytes si = 0u; si < eh.len; si++) {
                                if (eh.data[si] == '/') {
                                    start = si + 1u;
                                }
                            }
                            if (start + 3u < eh.len &&
                                eh.data[start] == 'l' && eh.data[start + 1u] == 'i' && eh.data[start + 2u] == 'b') {
                                start += 3u;
                                bytes end = start;
                                while (end < eh.len && eh.data[end] != '.') {
                                    end++;
                                }
                                bytes nlen = end - start;
                                if (nlen > 0u && !(nlen == 6u && memcmp(eh.data + start, "System", 6u) == 0)) {
                                    char *lstr = (char *) VexCompilerArena_alloc(&arena, nlen + 1u);
                                    memcpy(lstr, eh.data + start, nlen);
                                    lstr[nlen] = '\0';
                                    VexCli_addAutoLinkLib(&arena, &linkLibs, lstr);
                                }
                            }
                        } else {
                            for (bytes si = 0u; si + 10u <= eh.len; si++) {
                                if (memcmp(eh.data + si, ".framework", 10u) == 0 &&
                                    (si + 10u == eh.len || eh.data[si + 10u] == '/')) {
                                    bytes fstart = 0u;
                                    for (bytes k = 0u; k < si; k++) {
                                        if (eh.data[k] == '/') {
                                            fstart = k + 1u;
                                        }
                                    }
                                    bytes nlen = si - fstart;
                                    if (nlen > 0u) {
                                        char *fstr = (char *) VexCompilerArena_alloc(&arena, nlen + 1u);
                                        memcpy(fstr, eh.data + fstart, nlen);
                                        fstr[nlen] = '\0';
                                        VexCli_addAutoFramework(&arena, &frameworks, fstr);
                                    }
                                    break;
                                }
                            }
                        }
                    }
                }
                VexStrVec ldArgs;
                memset(&ldArgs, 0, sizeof(VexStrVec));
                VexStrVec_push(&arena, &ldArgs, "/usr/bin/ld");
                VexStrVec_push(&arena, &ldArgs, "-arch");
                VexStrVec_push(&arena, &ldArgs, "arm64");
                VexStrVec_push(&arena, &ldArgs, "-platform_version");
                VexStrVec_push(&arena, &ldArgs, "macos");
                VexStrVec_push(&arena, &ldArgs, "14.0.0");
                VexStrVec_push(&arena, &ldArgs, "14.0.0");
                VexStrVec_push(&arena, &ldArgs, "-syslibroot");
                VexStrVec_push(&arena, &ldArgs, sdkPath);
                if (isDylib) {
                    string bname = strrchr(bin, '/');
                    bname = bname ? (bname + 1) : bin;
                    char instFlag[512];
                    snprintf(instFlag, sizeof(instFlag), "@rpath/%s", bname);
                    VexStrVec_push(&arena, &ldArgs, "-dylib");
                    VexStrVec_push(&arena, &ldArgs, "-undefined");
                    VexStrVec_push(&arena, &ldArgs, "dynamic_lookup");
                    VexStrVec_push(&arena, &ldArgs, "-install_name");
                    VexStrVec_push(&arena, &ldArgs, VexCli_dupStr(&arena, instFlag));
                }
                VexStrVec_push(&arena, &ldArgs, "-o");
                VexStrVec_push(&arena, &ldArgs, VexCli_safePathArg(&arena, bin));
                VexStrVec_push(&arena, &ldArgs, VexCli_safePathArg(&arena, objPathBuf));
                if (vexHome) {
                    char shimArchive[PATH_MAX];
                    snprintf(shimArchive, sizeof(shimArchive), "%s/language/build/libvex_shims.a", vexHome);
                    if (VexCli_fileExists(shimArchive)) {
                        VexStrVec_push(&arena, &ldArgs, VexCli_dupStr(&arena, shimArchive));
                    }
                }
                for (bytes i = 0u; i < dynLibs.count; i++) {
                    VexStrVec_push(&arena, &ldArgs, VexCli_safePathArg(&arena, dynLibs.items[i]));
                }
                if (dynLibs.count > 0u) {
                    VexStrVec_push(&arena, &ldArgs, "-rpath");
                    VexStrVec_push(&arena, &ldArgs, "@executable_path");
                    VexStrVec_push(&arena, &ldArgs, "-rpath");
                    VexStrVec_push(&arena, &ldArgs, "@executable_path/../Frameworks");
                    for (bytes i = 0u; i < dynDirs.count; i++) {
                        VexStrVec_push(&arena, &ldArgs, "-rpath");
                        VexStrVec_push(&arena, &ldArgs, dynDirs.items[i]);
                    }
                }
                VexStrVec_push(&arena, &ldArgs, "-lSystem");
                for (bytes i = 0u; i < linkLibs.count; i++) {
                    char lbuf[256];
                    snprintf(lbuf, sizeof(lbuf), "-l%s", linkLibs.items[i]);
                    VexStrVec_push(&arena, &ldArgs, VexCli_dupStr(&arena, lbuf));
                }
                for (bytes i = 0u; i < frameworks.count; i++) {
                    VexStrVec_push(&arena, &ldArgs, "-framework");
                    VexStrVec_push(&arena, &ldArgs, frameworks.items[i]);
                }
                VexStrVec_push(&arena, &ldArgs, nullptr);
                i32 rc = VexCli_execExact((char *const *) ldArgs.items);
                if (rc != 0) {
                    vex_err_cli_link_failed_exit((i32)(rc));
                    ok = false;
                } else if (isDylib) {
                    char compOut[1024];
                    string dot = strrchr(bin, '.');
                    string sl = strrchr(bin, '/');
                    if (dot && (!sl || dot > sl)) {
                        bytes stemLen = (bytes) (dot - bin);
                        snprintf(compOut, sizeof(compOut), "%.*s.vexc", (i32) stemLen, bin);
                    } else {
                        snprintf(compOut, sizeof(compOut), "%s.vexc", bin);
                    }
                    if (!files[0].isFromVexc) {
                        VexCompUnit unit;
                        ok = vex_compactor_pack_file(&arena, &overseer, &mir, &files[0], &unit) &&
                             vex_compactor_write_file(&arena, &unit, compOut);
                    } else if (strcmp(inputPaths.items[0], compOut) != 0) {
                        bytes ilen = 0u;
                        char *ibuf = VexCli_readFile(&arena, inputPaths.items[0], &ilen);
                        if (ibuf) {
                            FILE *cf = fopen(compOut, "wb");
                            if (cf) {
                                (discard) fwrite(ibuf, 1u, ilen, cf);
                                fclose(cf);
                            } else {
                                ok = false;
                            }
                        } else {
                            ok = false;
                        }
                    }
                    if (ok) {
                        jsonOutPath = bin;
                        if (!isJson) {
                            printf("vexc: built dylib '%s' (+ '%s', native arm64, zero-clang)\n", bin, compOut);
                        }
                    }
                } else if (strcmp(cmd, "run") == 0) {
                    string runExe = strchr(bin, '/') ? bin : VexCli_safePathArg(&arena, bin);
                    if (!strchr(runExe, '/')) {
                        bytes blen = strlen(runExe);
                        char *rel = (char*) VexCompilerArena_alloc(&arena, blen + 3u);
                        rel[0] = '.';
                        rel[1] = '/';
                        memcpy(rel + 2, runExe, blen + 1u);
                        runExe = rel;
                    }
                    char *const runArgs[] = { (char*) runExe, nullptr };
                    i32 runRc = VexCli_execExact(runArgs);
                    ok = (runRc == 0);
                } else {
                    jsonOutPath = bin;
                    if (!isJson) {
                        printf("vexc: built '%s' (native arm64, zero-clang)\n", bin);
                    }
                }
            }
#else
            vex_diag_emit_raw(VEX_DIAG_ERR, nullptr, 0u, 0u, "vexc: native ARM64 Mach-O linking requires macOS arm64 bootstrap host\n");
            ok = false;
#endif
        }
        }
    }
    if (isJson) {
        vex_diag_set_sink(nullptr, nullptr);
        VexCli_emitJsonReport(&jsonBag, cmd, ok, fileCount, jsonOutPath);
    }
    VexCompilerArena_destroy(&arena);
    return ok ? 0 : 1;
}
