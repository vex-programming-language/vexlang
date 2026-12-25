#include "vex_front.h"
#include "vex_front_internal.h"

#include "base/base.h"
#include "check/check.h"
#include "compactor/compactor.h"
#include "diag/diag.h"
#include "doctor/doctor.h"
#include "lex/lex.h"
#include "overseer/overseer.h"
#include "parse/parse.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <mach-o/dyld.h>
#endif

struct VexFrontDiagState {
    char  *buf;
    size_t cap;
    size_t len;
};

struct VexFrontStrVec {
    string *items;
    bytes   count;
    bytes   cap;
};

static fn VexFront_diagSink(VexDiagSeverity sev, string code, string file,
                            u32 line, u32 col, string formattedLine, void *ud)
{
    (discard) code;
    (discard) file;
    (discard) line;
    (discard) col;
    if (sev != VEX_DIAG_ERR || !ud || !formattedLine) {
        return;
    }
    struct VexFrontDiagState *st = (struct VexFrontDiagState *) ud;
    if (!(*st).buf || (*st).cap <= 1u) {
        return;
    }
    size_t flen = strlen(formattedLine);
    if (flen == 0u) {
        return;
    }
    size_t avail = (*st).cap - 1u - (*st).len;
    if (avail == 0u) {
        return;
    }
    if (flen > avail) {
        flen = avail;
    }
    memcpy((*st).buf + (*st).len, formattedLine, flen);
    (*st).len = (*st).len + flen;
    (*st).buf[(*st).len] = '\0';
}

static fn VexFront_setErr(char *errBuf, size_t errCap, const char *msg)
{
    if (!errBuf || errCap == 0u || !msg) {
        return;
    }
    size_t len = strlen(msg);
    if (len >= errCap) {
        len = errCap - 1u;
    }
    memcpy(errBuf, msg, len);
    errBuf[len] = '\0';
}

static fn VexFrontStrVec_push(VexCompilerArena *arena, struct VexFrontStrVec *vec, string item)
{
    if ((*vec).count == (*vec).cap) {
        bytes next = (*vec).cap > 0u ? (*vec).cap * 2u : 16u;
        (*vec).items = (string *) VexCompilerArena_grow(
            arena, (*vec).items,
            (*vec).cap * sizeof(string),
            next * sizeof(string));
        (*vec).cap = next;
    }
    (*vec).items[(*vec).count] = item;
    (*vec).count = (*vec).count + 1u;
}

static bool VexFrontStrVec_contains(readonly struct VexFrontStrVec *vec, string item)
{
    for (bytes i = 0u; i < (*vec).count; i++) {
        if (strcmp((*vec).items[i], item) == 0) {
            return true;
        }
    }
    return false;
}

static bool VexFront_fileExists(string path)
{
    return path && access(path, R_OK) == 0;
}

static string VexFront_dupStr(VexCompilerArena *arena, string s)
{
    bytes len = strlen(s);
    char *copy = (char *) VexCompilerArena_alloc(arena, len + 1u);
    memcpy(copy, s, len + 1u);
    return copy;
}

static bool VexFront_isBuiltinSkip(VexStr name)
{
    return VexStr_equalsC(name, "Class") ||
           VexStr_equalsC(name, "Console") ||
           VexStr_equalsC(name, "Range") ||
           VexStr_equalsC(name, "Annotation") ||
           VexStr_equalsC(name, "Object") ||
           VexStr_equalsC(name, "Enum") ||
           VexStr_equalsC(name, "ObjC") ||
           VexStr_equalsC(name, "Discrete");
}

static char *VexFront_readFileArena(VexCompilerArena *arena, string path, bytes *outLen)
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
    char *buf = (char *) VexCompilerArena_alloc(arena, (bytes) sz + 1u);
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

static bool VexFront_exeDir(char *outBuf, size_t cap)
{
    if (!outBuf || cap == 0u) {
        return false;
    }
#if defined(__APPLE__)
    uint32_t sz = (uint32_t) cap;
    if (_NSGetExecutablePath(outBuf, &sz) != 0) {
        return false;
    }
#elif defined(__linux__)
    ssize_t n = readlink("/proc/self/exe", outBuf, cap - 1u);
    if (n <= 0) {
        return false;
    }
    outBuf[n] = '\0';
#else
    (discard) outBuf;
    (discard) cap;
    return false;
#endif
    char *slash = strrchr(outBuf, '/');
    if (!slash) {
        return false;
    }
    if (slash == outBuf) {
        outBuf[1] = '\0';
    } else {
        *slash = '\0';
    }
    return true;
}

static bool VexFront_hasStdlibMarker(string dir)
{
    char cand[1024];
    if (!dir || dir[0] == '\0') {
        return false;
    }
    snprintf(cand, sizeof(cand), "%s/library/core/primitive/Primitive.vex", dir);
    if (VexFront_fileExists(cand)) {
        return true;
    }
    snprintf(cand, sizeof(cand), "%s/library/core/lang/Console.vex", dir);
    if (VexFront_fileExists(cand)) {
        return true;
    }
    snprintf(cand, sizeof(cand), "%s/core/primitive/Primitive.vex", dir);
    if (VexFront_fileExists(cand)) {
        return true;
    }
    snprintf(cand, sizeof(cand), "%s/primitive/Primitive.vex", dir);
    if (VexFront_fileExists(cand)) {
        return true;
    }
    snprintf(cand, sizeof(cand), "%s/core/lang/Console.vex", dir);
    return VexFront_fileExists(cand);
}

static fn VexFront_addStdlibCandidate(VexCompilerArena *arena, struct VexFrontStrVec *dirs, string cand)
{
    if (!cand || cand[0] == '\0') {
        return;
    }
    if (VexFrontStrVec_contains(dirs, cand)) {
        return;
    }
    if (VexFront_hasStdlibMarker(cand)) {
        VexFrontStrVec_push(arena, dirs, VexFront_dupStr(arena, cand));
    }
}

static fn VexFront_collectStdlibDirs(VexCompilerArena *arena,
                                     const char *const *callerDirs, size_t callerDirCount,
                                     string virtualName,
                                     struct VexFrontStrVec *outDirs)
{
    for (size_t i = 0u; i < callerDirCount; i++) {
        if (callerDirs && callerDirs[i] && callerDirs[i][0] != '\0') {
            if (!VexFrontStrVec_contains(outDirs, callerDirs[i])) {
                VexFrontStrVec_push(arena, outDirs, VexFront_dupStr(arena, callerDirs[i]));
            }
        }
    }

    if (virtualName && virtualName[0] != '\0') {
        const char *slash = strrchr(virtualName, '/');
        if (slash) {
            bytes dlen = (bytes) (slash - virtualName);
            char *parent = (char *) VexCompilerArena_alloc(arena, dlen + 1u);
            if (dlen > 0u) {
                memcpy(parent, virtualName, dlen);
                parent[dlen] = '\0';
            } else {
                parent[0] = '/';
                parent[1] = '\0';
            }
            if (!VexFrontStrVec_contains(outDirs, parent)) {
                VexFrontStrVec_push(arena, outDirs, parent);
            }
        }
    }

    VexFront_addStdlibCandidate(arena, outDirs, ".");
    VexFront_addStdlibCandidate(arena, outDirs, "..");
    VexFront_addStdlibCandidate(arena, outDirs, "language/vex");

    const char *vexHome = getenv("VEX_HOME");
    if (vexHome && vexHome[0] != '\0' && !VexFrontStrVec_contains(outDirs, vexHome)) {
        VexFrontStrVec_push(arena, outDirs, VexFront_dupStr(arena, vexHome));
    }

    char exeDir[1024];
    if (VexFront_exeDir(exeDir, sizeof(exeDir))) {
        char rel[1040];
        snprintf(rel, sizeof(rel), "%s/..", exeDir);
        VexFront_addStdlibCandidate(arena, outDirs, rel);
        snprintf(rel, sizeof(rel), "%s/../..", exeDir);
        VexFront_addStdlibCandidate(arena, outDirs, rel);
        snprintf(rel, sizeof(rel), "%s/../../..", exeDir);
        VexFront_addStdlibCandidate(arena, outDirs, rel);
    }
}

static bool VexFront_basenameMatches(string path, VexStr name)
{
    if (!path || name.len == 0u) {
        return false;
    }
    string slash = strrchr(path, '/');
    string base = slash ? slash + 1 : path;
    string dot = strrchr(base, '.');
    bytes stemLen = dot ? (bytes) (dot - base) : strlen(base);
    if (stemLen >= 4u && memcmp(base, "err_", 4u) == 0) {
        return true;
    }
    if (stemLen != name.len) {
        return false;
    }
    return memcmp(base, name.data, stemLen) == 0;
}

static bool VexFront_fileMatchesPackage(string filePath, VexStr wantPkg)
{
    FILE *f = fopen(filePath, "rb");
    if (!f) {
        return false;
    }
    char buf[4096];
    bytes n = fread(buf, 1u, sizeof(buf) - 1u, f);
    fclose(f);
    buf[n] = '\0';
    bytes i = 0u;
    while (i < n) {
        bytes lineStart = i;
        while (i < n && buf[i] != '\n') {
            i = i + 1u;
        }
        bytes lineEnd = i;
        if (i < n && buf[i] == '\n') {
            i = i + 1u;
        }
        while (lineStart < lineEnd && (buf[lineStart] == ' ' || buf[lineStart] == '\t')) {
            lineStart = lineStart + 1u;
        }
        if (lineEnd - lineStart >= 9u && memcmp(buf + lineStart, "#package ", 9u) == 0) {
            bytes pStart = lineStart + 9u;
            while (pStart < lineEnd && (buf[pStart] == ' ' || buf[pStart] == '\t')) {
                pStart = pStart + 1u;
            }
            bytes pEnd = pStart;
            while (pEnd < lineEnd && buf[pEnd] != ' ' && buf[pEnd] != '\t' && buf[pEnd] != '\r' && buf[pEnd] != ';') {
                pEnd = pEnd + 1u;
            }
            return (pEnd - pStart) == wantPkg.len && memcmp(buf + pStart, wantPkg.data, wantPkg.len) == 0;
        }
    }
    return false;
}

static bool VexFront_scanDirForPackage(VexCompilerArena *arena, string rootDir,
                                       VexStr wantPkg, VexStr fileStem, u32 depth, string *outPath)
{
    if (depth > 8u) {
        return false;
    }
    DIR *d = opendir(rootDir);
    if (!d) {
        return false;
    }
    struct dirent *ent = readdir(d);
    while (ent) {
        string name = (*ent).d_name;
        if (name[0] != '.' && strcmp(name, "build") != 0 && strcmp(name, "obj") != 0) {
            char child[1024];
            snprintf(child, sizeof(child), "%s/%s", rootDir, name);
            struct stat st;
            if (stat(child, &st) == 0) {
                if (S_ISDIR(st.st_mode)) {
                    if (VexFront_scanDirForPackage(arena, child, wantPkg, fileStem, depth + 1u, outPath)) {
                        closedir(d);
                        return true;
                    }
                } else if (S_ISREG(st.st_mode)) {
                    bytes nlen = strlen(name);
                    if (nlen == fileStem.len + 4u &&
                        memcmp(name, fileStem.data, fileStem.len) == 0 &&
                        memcmp(name + fileStem.len, ".vex", 4u) == 0 &&
                        VexFront_fileMatchesPackage(child, wantPkg)) {
                        *outPath = VexFront_dupStr(arena, child);
                        closedir(d);
                        return true;
                    }
                }
            }
        }
        ent = readdir(d);
    }
    closedir(d);
    return false;
}

static bool VexFront_resolveImportPath(VexCompilerArena *arena, string fromFile,
                                       readonly struct VexFrontStrVec *stdlibDirs,
                                       VexImport imp, string *outPath)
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

    string slash = fromFile ? strrchr(fromFile, '/') : nullptr;
    if (slash) {
        bytes dirLen = (bytes) (slash - fromFile);
        snprintf(cand, sizeof(cand), "%.*s/%.*s.vex",
                 (i32) dirLen, fromFile,
                 (i32) fileStem.len, fileStem.data);
        if (VexFront_fileExists(cand)) {
            *outPath = VexFront_dupStr(arena, cand);
            return true;
        }
    } else {
        snprintf(cand, sizeof(cand), "%.*s.vex", (i32) fileStem.len, fileStem.data);
        if (VexFront_fileExists(cand)) {
            *outPath = VexFront_dupStr(arena, cand);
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

    if (VexFront_fileExists(relPath)) {
        *outPath = VexFront_dupStr(arena, relPath);
        return true;
    }

    for (bytes s = 0u; s < (*stdlibDirs).count; s++) {
        string stdlibDir = (*stdlibDirs).items[s];
        snprintf(cand, sizeof(cand), "%s/%s", stdlibDir, relPath);
        if (VexFront_fileExists(cand)) {
            *outPath = VexFront_dupStr(arena, cand);
            return true;
        }
        if (imp.path.len > 4u && memcmp(imp.path.data, "vex.", 4u) == 0) {
            snprintf(cand, sizeof(cand), "%s/library/core/%s", stdlibDir, relPath + 4);
            if (VexFront_fileExists(cand)) {
                *outPath = VexFront_dupStr(arena, cand);
                return true;
            }
            snprintf(cand, sizeof(cand), "%s/library/others/%s", stdlibDir, relPath + 4);
            if (VexFront_fileExists(cand)) {
                *outPath = VexFront_dupStr(arena, cand);
                return true;
            }
            snprintf(cand, sizeof(cand), "%s/core/%s", stdlibDir, relPath + 4);
            if (VexFront_fileExists(cand)) {
                *outPath = VexFront_dupStr(arena, cand);
                return true;
            }
            snprintf(cand, sizeof(cand), "%s/others/%s", stdlibDir, relPath + 4);
            if (VexFront_fileExists(cand)) {
                *outPath = VexFront_dupStr(arena, cand);
                return true;
            }
            snprintf(cand, sizeof(cand), "%s/additionals/%s", stdlibDir, relPath + 4);
            if (VexFront_fileExists(cand)) {
                *outPath = VexFront_dupStr(arena, cand);
                return true;
            }
            snprintf(cand, sizeof(cand), "%s/%s", stdlibDir, relPath + 4);
            if (VexFront_fileExists(cand)) {
                *outPath = VexFront_dupStr(arena, cand);
                return true;
            }
        }
        if (imp.path.len > 5u && memcmp(imp.path.data, "core.", 5u) == 0) {
            snprintf(cand, sizeof(cand), "%s/library/core/%s", stdlibDir, relPath + 5);
            if (VexFront_fileExists(cand)) {
                *outPath = VexFront_dupStr(arena, cand);
                return true;
            }
            snprintf(cand, sizeof(cand), "%s/%s", stdlibDir, relPath + 5);
            if (VexFront_fileExists(cand)) {
                *outPath = VexFront_dupStr(arena, cand);
                return true;
            }
        }
        if (imp.path.len > fileStem.len + 1u) {
            VexStr wantPkg;
            wantPkg.data = imp.path.data;
            wantPkg.len = imp.path.len - fileStem.len - 1u;
            snprintf(cand, sizeof(cand), "%s/library", stdlibDir);
            if (VexFront_scanDirForPackage(arena, cand, wantPkg, fileStem, 0u, outPath)) {
                return true;
            }
        }
        snprintf(cand, sizeof(cand), "%s/%.*s.vex",
                 stdlibDir, (i32) fileStem.len, fileStem.data);
        if (VexFront_fileExists(cand)) {
            *outPath = VexFront_dupStr(arena, cand);
            return true;
        }
    }

    return false;
}

static bool VexFront_appendFileSlot(VexCompilerArena *arena,
                                    VexFile **files, bytes *fileCount, bytes *fileCap,
                                    VexFile parsed)
{
    if (*fileCount == *fileCap) {
        bytes next = *fileCap > 0u ? *fileCap * 2u : 32u;
        VexFile *grown = (VexFile *) VexCompilerArena_grow(
            arena, *files, *fileCap * sizeof(VexFile), next * sizeof(VexFile));
        if (!grown) {
            return false;
        }
        *files = grown;
        *fileCap = next;
    }
    (*files)[*fileCount] = parsed;
    *fileCount = *fileCount + 1u;
    return true;
}

bool vex_front_compile_source(const char *src, size_t srcLen, const char *virtualName,
                              const char *const *stdlibDirs, size_t stdlibDirCount,
                              bool allowGpuShellOut,
                              uint8_t **outBytes, size_t *outLen,
                              char *errBuf, size_t errCap)
{
    if (errBuf && errCap > 0u) {
        errBuf[0] = '\0';
    }
    if (outBytes) {
        *outBytes = nullptr;
    }
    if (outLen) {
        *outLen = 0u;
    }
    if (!src || !outBytes || !outLen) {
        VexFront_setErr(errBuf, errCap, "error: [vex_front]: invalid arguments\n");
        return false;
    }

    VexCompilerArena arena;
    if (!VexCompilerArena_init(&arena, VEXC_ARENA_CAP)) {
        VexFront_setErr(errBuf, errCap, "error: [vex_front]: failed to initialize compiler arena\n");
        return false;
    }

    struct VexFrontDiagState diagState;
    diagState.buf = errBuf;
    diagState.cap = errCap;
    diagState.len = 0u;
    vex_diag_set_sink(VexFront_diagSink, &diagState);

    bool prevGpuShellOut = vex_compactor_set_allow_gpu_shell_out(allowGpuShellOut);
    bool ok = true;

    string vname = (virtualName && virtualName[0] != '\0') ? virtualName : "<memory>";

    struct VexFrontStrVec dirs;
    memset(&dirs, 0, sizeof(dirs));
    VexFront_collectStdlibDirs(&arena, stdlibDirs, stdlibDirCount, vname, &dirs);

    struct VexFrontStrVec worklist;
    memset(&worklist, 0, sizeof(worklist));

    VexFile *files = nullptr;
    bytes fileCount = 0u;
    bytes fileCap = 0u;

    char *srcCopy = (char *) VexCompilerArena_alloc(&arena, srcLen + 1u);
    if (!srcCopy) {
        VexFront_setErr(errBuf, errCap, "error: [vex_front]: out of arena memory\n");
        ok = false;
    } else {
        if (srcLen > 0u) {
            memcpy(srcCopy, src, srcLen);
        }
        srcCopy[srcLen] = '\0';
    }

    VexTokenList rootToks;
    memset(&rootToks, 0, sizeof(rootToks));
    if (ok && !vex_lex_all(&arena, srcCopy, srcLen, vname, &rootToks)) {
        ok = false;
    }

    VexFile rootFile;
    memset(&rootFile, 0, sizeof(rootFile));
    if (ok && !vex_parse_file(&arena, &rootToks, vname, srcCopy, &rootFile)) {
        ok = false;
    }

    if (ok) {
        if (rootFile.className.len > 0u &&
            !VexFront_basenameMatches(vname, rootFile.className) &&
            !(rootFile.primitiveAlias.len > 0u &&
              VexFront_basenameMatches(vname, rootFile.primitiveAlias))) {
            bytes synLen = rootFile.className.len + 5u;
            char *synName = (char *) VexCompilerArena_alloc(&arena, synLen);
            if (synName) {
                memcpy(synName, rootFile.className.data, rootFile.className.len);
                memcpy(synName + rootFile.className.len, ".vex", 5u);
                rootFile.filename = synName;
            }
        }

        if (!VexFront_appendFileSlot(&arena, &files, &fileCount, &fileCap, rootFile)) {
            ok = false;
        }
        for (bytes nIdx = 0u; ok && nIdx < files[0].nestedClassCount; nIdx++) {
            if (!VexFront_appendFileSlot(&arena, &files, &fileCount, &fileCap,
                                         files[0].nestedClasses[nIdx])) {
                ok = false;
            }
        }
    }

    if (ok) {
        for (bytes impIdx = 0u; impIdx < files[0].importCount; impIdx++) {
            VexImport imp = files[0].imports[impIdx];
            if (imp.isExtern || VexFront_isBuiltinSkip(imp.className)) {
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
            if (VexFront_resolveImportPath(&arena, vname, &dirs, imp, &resolved)) {
                if (!VexFrontStrVec_contains(&worklist, resolved)) {
                    VexFrontStrVec_push(&arena, &worklist, resolved);
                }
            } else {
                vex_err_import_cannot_resolve_import(
                    vname, (u32) imp.line,
                    VexStr_fromParts(imp.path.data, (bytes) ((i32) imp.path.len)));
                ok = false;
            }
        }
    }

    for (bytes idx = 0u; ok && idx < worklist.count; idx++) {
        string path = worklist.items[idx];
        bytes depLen = 0u;
        char *depSrc = VexFront_readFileArena(&arena, path, &depLen);
        if (!depSrc) {
            vex_err_cli_cannot_open(path);
            ok = false;
            break;
        }
        VexTokenList toks;
        if (!vex_lex_all(&arena, depSrc, depLen, path, &toks)) {
            ok = false;
            break;
        }
        VexFile depFile;
        if (!vex_parse_file(&arena, &toks, path, depSrc, &depFile)) {
            ok = false;
            break;
        }
        bytes parsedIdx = fileCount;
        if (!VexFront_appendFileSlot(&arena, &files, &fileCount, &fileCap, depFile)) {
            ok = false;
            break;
        }
        for (bytes nIdx = 0u; nIdx < files[parsedIdx].nestedClassCount; nIdx++) {
            if (!VexFront_appendFileSlot(&arena, &files, &fileCount, &fileCap,
                                         files[parsedIdx].nestedClasses[nIdx])) {
                ok = false;
                break;
            }
        }
        for (bytes impIdx = 0u; ok && impIdx < files[parsedIdx].importCount; impIdx++) {
            VexImport imp = files[parsedIdx].imports[impIdx];
            if (imp.isExtern || VexFront_isBuiltinSkip(imp.className)) {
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
            if (VexFront_resolveImportPath(&arena, path, &dirs, imp, &resolved)) {
                if (!VexFrontStrVec_contains(&worklist, resolved)) {
                    VexFrontStrVec_push(&arena, &worklist, resolved);
                }
            } else {
                vex_err_import_cannot_resolve_import(
                    path, (u32) imp.line,
                    VexStr_fromParts(imp.path.data, (bytes) ((i32) imp.path.len)));
                ok = false;
            }
        }
    }

    if (ok) {
        static readonly string preludeNames[] = {
            "Primitive", "AnnotationTarget", "AnnotationRetention", "AnnotationCategory", "Annotation",
            "Array", "Atomic", "Coexist", "Final", "Future", "Lazy", "Mail", "Maybe",
            "Paged", "Probable", "Reactive", "Secure", "Sync", "Transient", "Try", "Virtual",
            "Vec2", "Vec3", "Vec4", "Mat2", "Mat3", "Mat4", "Rect"
        };
        bytes preludeCount = sizeof(preludeNames) / sizeof(preludeNames[0]);
        string primDir = nullptr;
        for (bytes s = 0u; s < dirs.count && !primDir; s++) {
            string base = dirs.items[s];
            bytes blen = strlen(base);
            char *p0 = (char *) VexCompilerArena_alloc(&arena, blen + 40u);
            snprintf(p0, blen + 40u, "%s/library/core/primitive/Primitive.vex", base);
            if (VexFront_fileExists(p0)) {
                char *d0 = (char *) VexCompilerArena_alloc(&arena, blen + 26u);
                snprintf(d0, blen + 26u, "%s/library/core/primitive", base);
                primDir = d0;
                break;
            }
            char *p1 = (char *) VexCompilerArena_alloc(&arena, blen + 32u);
            snprintf(p1, blen + 32u, "%s/core/primitive/Primitive.vex", base);
            if (VexFront_fileExists(p1)) {
                char *d1 = (char *) VexCompilerArena_alloc(&arena, blen + 18u);
                snprintf(d1, blen + 18u, "%s/core/primitive", base);
                primDir = d1;
                break;
            }
            char *p2 = (char *) VexCompilerArena_alloc(&arena, blen + 28u);
            snprintf(p2, blen + 28u, "%s/primitive/Primitive.vex", base);
            if (VexFront_fileExists(p2)) {
                char *d2 = (char *) VexCompilerArena_alloc(&arena, blen + 14u);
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
                char *ppath = (char *) VexCompilerArena_alloc(&arena, plen);
                snprintf(ppath, plen, "%s/%s.vex", primDir, cname);
                if (!VexFront_fileExists(ppath)) {
                    continue;
                }
                bytes pSrcLen = 0u;
                char *pSrc = VexFront_readFileArena(&arena, ppath, &pSrcLen);
                if (!pSrc) {
                    continue;
                }
                VexTokenList toks;
                if (!vex_lex_all(&arena, pSrc, pSrcLen, ppath, &toks)) {
                    ok = false;
                    break;
                }
                VexFile pFile;
                if (!vex_parse_file(&arena, &toks, ppath, pSrc, &pFile)) {
                    ok = false;
                    break;
                }
                bytes parsedIdx = fileCount;
                if (!VexFront_appendFileSlot(&arena, &files, &fileCount, &fileCap, pFile)) {
                    ok = false;
                    break;
                }
                for (bytes nIdx = 0u; nIdx < files[parsedIdx].nestedClassCount; nIdx++) {
                    if (!VexFront_appendFileSlot(&arena, &files, &fileCount, &fileCap,
                                                 files[parsedIdx].nestedClasses[nIdx])) {
                        ok = false;
                        break;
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
                char *epath = (char *) VexCompilerArena_alloc(&arena, eplen);
                snprintf(epath, eplen, "%s/../error/Error.vex", primDir);
                if (VexFront_fileExists(epath)) {
                    bytes eSrcLen = 0u;
                    char *eSrc = VexFront_readFileArena(&arena, epath, &eSrcLen);
                    if (eSrc) {
                        VexTokenList etoks;
                        VexFile eFile;
                        if (vex_lex_all(&arena, eSrc, eSrcLen, epath, &etoks) &&
                            vex_parse_file(&arena, &etoks, epath, eSrc, &eFile)) {
                            (discard) VexFront_appendFileSlot(&arena, &files, &fileCount, &fileCap, eFile);
                        }
                    }
                }
            }
        }
    }

    VexOverseer overseer;
    memset(&overseer, 0, sizeof(overseer));
    if (ok) {
        ok = vex_overseer_run(&overseer, &arena, files, fileCount, false);
    }

    VexMirProgram mir;
    memset(&mir, 0, sizeof(mir));
    if (ok) {
        bool docOk = vex_doctor_check(&overseer, &mir);
        bool chkOk = vex_check_program(&overseer, &arena, files, fileCount);
        ok = docOk && chkOk;
    }

    VexCompUnit unit;
    memset(&unit, 0, sizeof(unit));
    if (ok) {
        ok = vex_compactor_pack_file(&arena, &overseer, &mir, &files[0], &unit);
    }

    u8 *arenaBytes = nullptr;
    bytes arenaLen = 0u;
    if (ok) {
        ok = vex_compactor_write_bytes(&arena, &unit, &arenaBytes, &arenaLen);
    }

    if (ok) {
        size_t allocLen = arenaLen > 0u ? (size_t) arenaLen : 1u;
        uint8_t *copy = (uint8_t *) malloc(allocLen);
        if (!copy) {
            VexFront_setErr(errBuf, errCap, "error: [vex_front]: out of memory copying .vexc bytes\n");
            ok = false;
        } else {
            if (arenaLen > 0u) {
                memcpy(copy, arenaBytes, (size_t) arenaLen);
            }
            *outBytes = copy;
            *outLen = (size_t) arenaLen;
        }
    }

    (discard) vex_compactor_set_allow_gpu_shell_out(prevGpuShellOut);
    vex_diag_set_sink(nullptr, nullptr);
    VexCompilerArena_destroy(&arena);
    return ok;
}

bool vex_front_compile_file(const char *path,
                            const char *const *stdlibDirs, size_t stdlibDirCount,
                            bool allowGpuShellOut,
                            uint8_t **outBytes, size_t *outLen,
                            char *errBuf, size_t errCap)
{
    if (errBuf && errCap > 0u) {
        errBuf[0] = '\0';
    }
    if (outBytes) {
        *outBytes = nullptr;
    }
    if (outLen) {
        *outLen = 0u;
    }
    if (!path || path[0] == '\0' || !outBytes || !outLen) {
        VexFront_setErr(errBuf, errCap, "error: [vex_front]: invalid file path\n");
        return false;
    }

    FILE *f = fopen(path, "rb");
    if (!f) {
        VexFront_setErr(errBuf, errCap, "error: [vex_front]: cannot open source file\n");
        return false;
    }
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        VexFront_setErr(errBuf, errCap, "error: [vex_front]: cannot seek source file\n");
        return false;
    }
    long sz = ftell(f);
    if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        VexFront_setErr(errBuf, errCap, "error: [vex_front]: cannot size source file\n");
        return false;
    }

    char *buf = (char *) malloc((size_t) sz + 1u);
    if (!buf) {
        fclose(f);
        VexFront_setErr(errBuf, errCap, "error: [vex_front]: out of memory reading source file\n");
        return false;
    }

    size_t n = 0u;
    if (sz > 0) {
        n = fread(buf, 1u, (size_t) sz, f);
    }
    buf[n] = '\0';
    fclose(f);

    bool ok = vex_front_compile_source(buf, n, path, stdlibDirs, stdlibDirCount,
                                       allowGpuShellOut, outBytes, outLen, errBuf, errCap);
    free(buf);
    return ok;
}

static char *VexFront_heapDupParts(string data, bytes len)
{
    char *out = (char *) malloc(len + 1u);
    if (!out) {
        return nullptr;
    }
    if (len > 0u && data) {
        memcpy(out, data, len);
    }
    out[len] = '\0';
    return out;
}

static char *VexFront_heapDupC(string s)
{
    if (!s) {
        return VexFront_heapDupParts("", 0u);
    }
    return VexFront_heapDupParts(s, strlen(s));
}

static char *VexFront_heapDupVex(VexStr s)
{
    return VexFront_heapDupParts(s.data, s.len);
}

static char *VexFront_heapDupType(VexStr typeName, bool isSlice)
{
    bytes extra = isSlice ? 2u : 0u;
    char *out = (char *) malloc(typeName.len + extra + 1u);
    if (!out) {
        return nullptr;
    }
    if (typeName.len > 0u && typeName.data) {
        memcpy(out, typeName.data, typeName.len);
    }
    if (isSlice) {
        out[typeName.len] = '[';
        out[typeName.len + 1u] = ']';
    }
    out[typeName.len + extra] = '\0';
    return out;
}

static fn VexFrontDiagVec_push(VexFrontDiagVec *vec, VexFrontDiag item)
{
    if ((*vec).count == (*vec).cap) {
        size_t next = (*vec).cap > 0u ? (*vec).cap * 2u : 32u;
        VexFrontDiag *grown = (VexFrontDiag *) realloc((*vec).items, next * sizeof(VexFrontDiag));
        if (!grown) {
            return;
        }
        (*vec).items = grown;
        (*vec).cap = next;
    }
    (*vec).items[(*vec).count] = item;
    (*vec).count = (*vec).count + 1u;
}

static fn VexFrontSymVec_push(VexFrontSymVec *vec, VexFrontSymbol item)
{
    if ((*vec).count == (*vec).cap) {
        size_t next = (*vec).cap > 0u ? (*vec).cap * 2u : 64u;
        VexFrontSymbol *grown = (VexFrontSymbol *) realloc((*vec).items, next * sizeof(VexFrontSymbol));
        if (!grown) {
            return;
        }
        (*vec).items = grown;
        (*vec).cap = next;
    }
    (*vec).items[(*vec).count] = item;
    (*vec).count = (*vec).count + 1u;
}

static fn VexFrontImpVec_push(VexFrontImpVec *vec, VexFrontImport item)
{
    if ((*vec).count == (*vec).cap) {
        size_t next = (*vec).cap > 0u ? (*vec).cap * 2u : 16u;
        VexFrontImport *grown = (VexFrontImport *) realloc((*vec).items, next * sizeof(VexFrontImport));
        if (!grown) {
            return;
        }
        (*vec).items = grown;
        (*vec).cap = next;
    }
    (*vec).items[(*vec).count] = item;
    (*vec).count = (*vec).count + 1u;
}

static fn VexFrontExprVec_push(VexFrontExprVec *vec, VexFrontExprInfo item)
{
    if ((*vec).count == (*vec).cap) {
        size_t next = (*vec).cap > 0u ? (*vec).cap * 2u : 64u;
        VexFrontExprInfo *grown = (VexFrontExprInfo *) realloc((*vec).items, next * sizeof(VexFrontExprInfo));
        if (!grown) {
            return;
        }
        (*vec).items = grown;
        (*vec).cap = next;
    }
    (*vec).items[(*vec).count] = item;
    (*vec).count = (*vec).count + 1u;
}

static string VexFront_cleanDiagMessage(string formattedLine)
{
    if (!formattedLine) {
        return "";
    }
    string bracket = strstr(formattedLine, "]: ");
    if (bracket) {
        return bracket + 3;
    }
    return formattedLine;
}

static fn VexFront_analyzeDiagSink(VexDiagSeverity sev, string code, string file,
                                   u32 line, u32 col, string formattedLine, void *ud)
{
    if (!ud) {
        return;
    }
    VexFrontDiagVec *vec = (VexFrontDiagVec *) ud;
    string clean = VexFront_cleanDiagMessage(formattedLine);
    bytes mlen = strlen(clean);
    while (mlen > 0u && (clean[mlen - 1u] == '\n' || clean[mlen - 1u] == '\r')) {
        mlen = mlen - 1u;
    }
    VexFrontDiag d;
    memset(&d, 0, sizeof(d));
    d.severity = (uint8_t) sev;
    d.code = VexFront_heapDupC(code ? code : "");
    d.file = VexFront_heapDupC(file ? file : "");
    d.line = (uint32_t) line;
    d.col = (uint32_t) col;
    d.message = VexFront_heapDupParts(clean, mlen);
    VexFrontDiagVec_push(vec, d);
}

static fn VexFront_formatMethodSig(readonly VexMethod *m, char *buf, size_t cap)
{
    size_t pos = 0u;
    if ((*m).isConstruct) {
        pos = (size_t) snprintf(buf, cap, "construct(");
    } else {
        pos = (size_t) snprintf(buf, cap, "%.*s%s %.*s(",
                                (i32) (*m).returnType.len, (*m).returnType.data ? (*m).returnType.data : "",
                                (*m).returnIsSlice ? "[]" : "",
                                (i32) (*m).name.len, (*m).name.data ? (*m).name.data : "");
    }
    if (pos >= cap) {
        pos = cap - 1u;
    }
    bool first = true;
    if ((*m).hasSelf && !(*m).isConstruct) {
        int w = snprintf(buf + pos, cap - pos, "self");
        if (w > 0) {
            pos = pos + (size_t) w;
            if (pos >= cap) {
                pos = cap - 1u;
            }
        }
        first = false;
    }
    for (bytes i = 0u; i < (*m).paramCount && pos + 2u < cap; i++) {
        VexParam p = (*m).params[i];
        if (p.isSelf) {
            continue;
        }
        int w = snprintf(buf + pos, cap - pos, "%s%.*s%s %.*s",
                         first ? "" : ", ",
                         (i32) p.typeName.len, p.typeName.data ? p.typeName.data : "",
                         p.isSlice ? "[]" : "",
                         (i32) p.name.len, p.name.data ? p.name.data : "");
        if (w > 0) {
            pos = pos + (size_t) w;
            if (pos >= cap) {
                pos = cap - 1u;
            }
        }
        first = false;
    }
    if (pos + 2u <= cap) {
        buf[pos] = ')';
        buf[pos + 1u] = '\0';
    }
}

static bool VexFront_collectLocalStmt(readonly VexStmt *s, any ud)
{
    if (!s || !ud) {
        return true;
    }
    VexFrontLocalCtx *ctx = (VexFrontLocalCtx *) ud;
    if ((*s).kind == VEX_STMT_VAR_DECL && (*s).as.varDecl.varName.len > 0u) {
        char sig[256];
        snprintf(sig, sizeof(sig), "%.*s%s %.*s",
                 (i32) (*s).as.varDecl.typeName.len,
                 (*s).as.varDecl.typeName.data ? (*s).as.varDecl.typeName.data : "",
                 (*s).as.varDecl.isSlice ? "[]" : "",
                 (i32) (*s).as.varDecl.varName.len, (*s).as.varDecl.varName.data);
        VexFrontSymbol sym;
        memset(&sym, 0, sizeof(sym));
        sym.kind = (uint8_t) VEX_FSYM_LOCAL;
        sym.name = VexFront_heapDupVex((*s).as.varDecl.varName);
        sym.owner = VexFront_heapDupC((*ctx).ownerName);
        sym.typeName = VexFront_heapDupType((*s).as.varDecl.typeName, (*s).as.varDecl.isSlice);
        sym.signature = VexFront_heapDupC(sig);
        sym.doc = VexFront_heapDupC("");
        sym.file = VexFront_heapDupC((*ctx).fileName);
        sym.line = (uint32_t) (*s).line;
        sym.scopeStartLine = (*ctx).scopeStartLine;
        sym.scopeEndLine = (*ctx).scopeEndLine;
        sym.isPrimaryFile = true;
        VexFrontSymVec_push((*ctx).syms, sym);
    } else if ((*s).kind == VEX_STMT_FOR_IN && (*s).as.forIn.varName.len > 0u) {
        char sig[256];
        snprintf(sig, sizeof(sig), "%.*s%s %.*s",
                 (i32) (*s).as.forIn.typeName.len,
                 (*s).as.forIn.typeName.data ? (*s).as.forIn.typeName.data : "",
                 (*s).as.forIn.isSlice ? "[]" : "",
                 (i32) (*s).as.forIn.varName.len, (*s).as.forIn.varName.data);
        VexFrontSymbol sym;
        memset(&sym, 0, sizeof(sym));
        sym.kind = (uint8_t) VEX_FSYM_LOCAL;
        sym.name = VexFront_heapDupVex((*s).as.forIn.varName);
        sym.owner = VexFront_heapDupC((*ctx).ownerName);
        sym.typeName = VexFront_heapDupType((*s).as.forIn.typeName, (*s).as.forIn.isSlice);
        sym.signature = VexFront_heapDupC(sig);
        sym.doc = VexFront_heapDupC("");
        sym.file = VexFront_heapDupC((*ctx).fileName);
        sym.line = (uint32_t) (*s).line;
        sym.scopeStartLine = (*ctx).scopeStartLine;
        sym.scopeEndLine = (*ctx).scopeEndLine;
        sym.isPrimaryFile = true;
        VexFrontSymVec_push((*ctx).syms, sym);
    } else if ((*s).kind == VEX_STMT_FOR_C) {
        for (bytes i = 0u; i < (*s).as.forC.initCount; i++) {
            VexForInitVar v = (*s).as.forC.inits[i];
            if (v.varName.len == 0u) {
                continue;
            }
            char sig[256];
            snprintf(sig, sizeof(sig), "%.*s%s %.*s",
                     (i32) v.typeName.len, v.typeName.data ? v.typeName.data : "",
                     v.isSlice ? "[]" : "",
                     (i32) v.varName.len, v.varName.data);
            VexFrontSymbol sym;
            memset(&sym, 0, sizeof(sym));
            sym.kind = (uint8_t) VEX_FSYM_LOCAL;
            sym.name = VexFront_heapDupVex(v.varName);
            sym.owner = VexFront_heapDupC((*ctx).ownerName);
            sym.typeName = VexFront_heapDupType(v.typeName, v.isSlice);
            sym.signature = VexFront_heapDupC(sig);
            sym.doc = VexFront_heapDupC("");
            sym.file = VexFront_heapDupC((*ctx).fileName);
            sym.line = (uint32_t) (*s).line;
            sym.scopeStartLine = (*ctx).scopeStartLine;
            sym.scopeEndLine = (*ctx).scopeEndLine;
            sym.isPrimaryFile = true;
            VexFrontSymVec_push((*ctx).syms, sym);
        }
    }
    return true;
}

static bool VexFront_maxLineStmt(readonly VexStmt *s, any ud)
{
    if (!s || !ud) {
        return true;
    }
    uint32_t *maxLine = (uint32_t *) ud;
    if ((uint32_t) (*s).line > *maxLine) {
        *maxLine = (uint32_t) (*s).line;
    }
    return true;
}

static fn VexFront_collectFileSymbols(readonly VexFile *f, bool isPrimary,
                                      string reportFile, VexFrontSymVec *syms)
{
    string fname = reportFile ? reportFile : ((*f).filename ? (*f).filename : "");
    char ownerBuf[256];
    snprintf(ownerBuf, sizeof(ownerBuf), "%.*s",
             (i32) (*f).className.len, (*f).className.data ? (*f).className.data : "");

    if ((*f).className.len > 0u) {
        char sig[512];
        if ((*f).parentName.len > 0u) {
            snprintf(sig, sizeof(sig), "%sclass %.*s : %.*s",
                     (*f).isAbstract ? "abstract " : ((*f).isFinal ? "final " : ""),
                     (i32) (*f).className.len, (*f).className.data,
                     (i32) (*f).parentName.len, (*f).parentName.data);
        } else {
            snprintf(sig, sizeof(sig), "%sclass %.*s",
                     (*f).isAbstract ? "abstract " : ((*f).isFinal ? "final " : ""),
                     (i32) (*f).className.len, (*f).className.data);
        }
        VexFrontSymbol cls;
        memset(&cls, 0, sizeof(cls));
        cls.kind = (uint8_t) VEX_FSYM_CLASS;
        cls.name = VexFront_heapDupVex((*f).className);
        cls.owner = VexFront_heapDupC("");
        cls.typeName = VexFront_heapDupVex((*f).className);
        cls.signature = VexFront_heapDupC(sig);
        cls.doc = VexFront_heapDupVex((*f).docComment);
        cls.file = VexFront_heapDupC(fname);
        cls.line = 1u;
        cls.isPrimaryFile = isPrimary;
        cls.isPrivate = (*f).isPrivate;
        VexFrontSymVec_push(syms, cls);
    }

    for (bytes i = 0u; i < (*f).fieldCount; i++) {
        VexField fld = (*f).fields[i];
        char sig[256];
        snprintf(sig, sizeof(sig), "%.*s%s %.*s",
                 (i32) fld.typeName.len, fld.typeName.data ? fld.typeName.data : "",
                 fld.isSlice ? "[]" : "",
                 (i32) fld.name.len, fld.name.data ? fld.name.data : "");
        VexFrontSymbol sym;
        memset(&sym, 0, sizeof(sym));
        sym.kind = (uint8_t) VEX_FSYM_FIELD;
        sym.name = VexFront_heapDupVex(fld.name);
        sym.owner = VexFront_heapDupC(ownerBuf);
        sym.typeName = VexFront_heapDupType(fld.typeName, fld.isSlice);
        sym.signature = VexFront_heapDupC(sig);
        sym.doc = VexFront_heapDupVex(fld.docComment);
        sym.file = VexFront_heapDupC(fname);
        sym.line = (uint32_t) fld.line;
        sym.isPrimaryFile = isPrimary;
        sym.isPrivate = fld.isPrivate;
        VexFrontSymVec_push(syms, sym);
    }

    for (bytes i = 0u; i < (*f).modVarCount; i++) {
        VexModuleVar mv = (*f).modVars[i];
        char sig[256];
        snprintf(sig, sizeof(sig), "%.*s%s %.*s",
                 (i32) mv.typeName.len, mv.typeName.data ? mv.typeName.data : "",
                 mv.isSlice ? "[]" : "",
                 (i32) mv.name.len, mv.name.data ? mv.name.data : "");
        VexFrontSymbol sym;
        memset(&sym, 0, sizeof(sym));
        sym.kind = (uint8_t) VEX_FSYM_MOD_VAR;
        sym.name = VexFront_heapDupVex(mv.name);
        sym.owner = VexFront_heapDupC(ownerBuf);
        sym.typeName = VexFront_heapDupType(mv.typeName, mv.isSlice);
        sym.signature = VexFront_heapDupC(sig);
        sym.doc = VexFront_heapDupC("");
        sym.file = VexFront_heapDupC(fname);
        sym.line = (uint32_t) mv.line;
        sym.isPrimaryFile = isPrimary;
        sym.isStatic = true;
        VexFrontSymVec_push(syms, sym);
    }

    for (bytes i = 0u; i < (*f).enumCount; i++) {
        VexEnumDecl en = (*f).enums[i];
        char enName[256];
        snprintf(enName, sizeof(enName), "%.*s",
                 (i32) en.name.len, en.name.data ? en.name.data : "");
        char sig[300];
        snprintf(sig, sizeof(sig), "enum %s", enName);
        VexFrontSymbol sym;
        memset(&sym, 0, sizeof(sym));
        sym.kind = (uint8_t) VEX_FSYM_ENUM;
        sym.name = VexFront_heapDupVex(en.name);
        sym.owner = VexFront_heapDupC(ownerBuf);
        sym.typeName = VexFront_heapDupVex(en.name);
        sym.signature = VexFront_heapDupC(sig);
        sym.doc = VexFront_heapDupC("");
        sym.file = VexFront_heapDupC(fname);
        sym.line = (uint32_t) en.line;
        sym.isPrimaryFile = isPrimary;
        VexFrontSymVec_push(syms, sym);

        for (bytes v = 0u; v < en.variantCount; v++) {
            char vsig[320];
            snprintf(vsig, sizeof(vsig), "%s.%.*s",
                     enName, (i32) en.variants[v].len,
                     en.variants[v].data ? en.variants[v].data : "");
            VexFrontSymbol vsym;
            memset(&vsym, 0, sizeof(vsym));
            vsym.kind = (uint8_t) VEX_FSYM_ENUM_MEMBER;
            vsym.name = VexFront_heapDupVex(en.variants[v]);
            vsym.owner = VexFront_heapDupC(enName);
            vsym.typeName = VexFront_heapDupC(enName);
            vsym.signature = VexFront_heapDupC(vsig);
            vsym.doc = VexFront_heapDupC("");
            vsym.file = VexFront_heapDupC(fname);
            vsym.line = (uint32_t) en.line;
            vsym.isPrimaryFile = isPrimary;
            vsym.isStatic = true;
            VexFrontSymVec_push(syms, vsym);
        }
    }

    for (bytes i = 0u; i < (*f).annotationCount; i++) {
        VexAnnotationItem an = (*f).annotations[i];
        char sig[256];
        snprintf(sig, sizeof(sig), "#%.*s",
                 (i32) an.name.len, an.name.data ? an.name.data : "");
        VexFrontSymbol sym;
        memset(&sym, 0, sizeof(sym));
        sym.kind = (uint8_t) VEX_FSYM_ANNOTATION;
        sym.name = VexFront_heapDupVex(an.name);
        sym.owner = VexFront_heapDupC(ownerBuf);
        sym.typeName = VexFront_heapDupC("Annotation");
        sym.signature = VexFront_heapDupC(sig);
        sym.doc = VexFront_heapDupC("");
        sym.file = VexFront_heapDupC(fname);
        sym.line = (uint32_t) an.line;
        sym.isPrimaryFile = isPrimary;
        sym.isPrivate = an.isPrivate;
        VexFrontSymVec_push(syms, sym);
    }

    for (bytes i = 0u; i < (*f).methodCount; i++) {
        readonly VexMethod *m = &(*f).methods[i];
        char sig[512];
        VexFront_formatMethodSig(m, sig, sizeof(sig));
        VexFrontSymbol sym;
        memset(&sym, 0, sizeof(sym));
        sym.kind = (uint8_t) ((*m).isConstruct ? VEX_FSYM_CONSTRUCTOR : VEX_FSYM_METHOD);
        sym.name = (*m).isConstruct ? VexFront_heapDupC("construct") : VexFront_heapDupVex((*m).name);
        sym.owner = VexFront_heapDupC(ownerBuf);
        sym.typeName = (*m).isConstruct
            ? VexFront_heapDupC(ownerBuf)
            : VexFront_heapDupType((*m).returnType, (*m).returnIsSlice);
        sym.signature = VexFront_heapDupC(sig);
        sym.doc = VexFront_heapDupVex((*m).docComment);
        sym.file = VexFront_heapDupC(fname);
        sym.line = (uint32_t) (*m).line;
        sym.isPrimaryFile = isPrimary;
        sym.isStatic = !(*m).hasSelf && !(*m).isConstruct;
        sym.isPrivate = (*m).isPrivate;
        VexFrontSymVec_push(syms, sym);

        if (isPrimary) {
            uint32_t endLine = (uint32_t) (*m).line;
            vex_ast_walk_stmts((*m).body, (*m).bodyCount, nullptr, VexFront_maxLineStmt, &endLine);
            endLine = endLine + 2u;

            for (bytes p = 0u; p < (*m).paramCount; p++) {
                VexParam pr = (*m).params[p];
                if (pr.isSelf || pr.name.len == 0u) {
                    continue;
                }
                char psig[256];
                snprintf(psig, sizeof(psig), "%.*s%s %.*s",
                         (i32) pr.typeName.len, pr.typeName.data ? pr.typeName.data : "",
                         pr.isSlice ? "[]" : "",
                         (i32) pr.name.len, pr.name.data);
                VexFrontSymbol psym;
                memset(&psym, 0, sizeof(psym));
                psym.kind = (uint8_t) VEX_FSYM_PARAM;
                psym.name = VexFront_heapDupVex(pr.name);
                psym.owner = VexFront_heapDupC(ownerBuf);
                psym.typeName = VexFront_heapDupType(pr.typeName, pr.isSlice);
                psym.signature = VexFront_heapDupC(psig);
                psym.doc = VexFront_heapDupC("");
                psym.file = VexFront_heapDupC(fname);
                psym.line = (uint32_t) (pr.line > 0u ? pr.line : (*m).line);
                psym.scopeStartLine = (uint32_t) (*m).line;
                psym.scopeEndLine = endLine;
                psym.isPrimaryFile = true;
                VexFrontSymVec_push(syms, psym);
            }

            VexFrontLocalCtx lctx;
            lctx.syms = syms;
            lctx.ownerName = ownerBuf;
            lctx.fileName = fname;
            lctx.scopeStartLine = (uint32_t) (*m).line;
            lctx.scopeEndLine = endLine;
            vex_ast_walk_stmts((*m).body, (*m).bodyCount, nullptr, VexFront_collectLocalStmt, &lctx);
        }
    }
}

bool vex_front_analyze_source(const char *src, size_t srcLen, const char *virtualName,
                              const char *const *stdlibDirs, size_t stdlibDirCount,
                              VexFrontAnalysis *out)
{
    if (!out) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    if (!src) {
        return false;
    }

    VexCompilerArena arena;
    if (!VexCompilerArena_init(&arena, VEXC_ARENA_CAP)) {
        return false;
    }

    VexFrontDiagVec diagVec;
    memset(&diagVec, 0, sizeof(diagVec));
    VexFrontSymVec symVec;
    memset(&symVec, 0, sizeof(symVec));
    VexFrontImpVec impVec;
    memset(&impVec, 0, sizeof(impVec));
    VexFrontExprVec exprVec;
    memset(&exprVec, 0, sizeof(exprVec));

    vex_diag_set_sink(VexFront_analyzeDiagSink, &diagVec);

    string vname = (virtualName && virtualName[0] != '\0') ? virtualName : "<memory>";

    struct VexFrontStrVec dirs;
    memset(&dirs, 0, sizeof(dirs));
    VexFront_collectStdlibDirs(&arena, stdlibDirs, stdlibDirCount, vname, &dirs);

    struct VexFrontStrVec worklist;
    memset(&worklist, 0, sizeof(worklist));

    VexFile *files = nullptr;
    bytes fileCount = 0u;
    bytes fileCap = 0u;

    char *srcCopy = (char *) VexCompilerArena_alloc(&arena, srcLen + 1u);
    bool parseOk = false;
    bool importsOk = true;
    if (srcCopy) {
        if (srcLen > 0u) {
            memcpy(srcCopy, src, srcLen);
        }
        srcCopy[srcLen] = '\0';

        VexTokenList rootToks;
        memset(&rootToks, 0, sizeof(rootToks));
        if (vex_lex_all(&arena, srcCopy, srcLen, vname, &rootToks)) {
            VexFile rootFile;
            memset(&rootFile, 0, sizeof(rootFile));
            if (vex_parse_file(&arena, &rootToks, vname, srcCopy, &rootFile)) {
                parseOk = true;
                if (rootFile.className.len > 0u &&
                    !VexFront_basenameMatches(vname, rootFile.className) &&
                    !(rootFile.primitiveAlias.len > 0u &&
                      VexFront_basenameMatches(vname, rootFile.primitiveAlias))) {
                    bytes synLen = rootFile.className.len + 5u;
                    char *synName = (char *) VexCompilerArena_alloc(&arena, synLen);
                    if (synName) {
                        memcpy(synName, rootFile.className.data, rootFile.className.len);
                        memcpy(synName + rootFile.className.len, ".vex", 5u);
                        rootFile.filename = synName;
                    }
                }
                if (VexFront_appendFileSlot(&arena, &files, &fileCount, &fileCap, rootFile)) {
                    for (bytes nIdx = 0u; nIdx < files[0].nestedClassCount; nIdx++) {
                        (discard) VexFront_appendFileSlot(&arena, &files, &fileCount, &fileCap,
                                                          files[0].nestedClasses[nIdx]);
                    }
                }
            }
        }
    }

    (*out).parseOk = parseOk;
    if (parseOk && fileCount > 0u) {
        (*out).primaryClass = VexFront_heapDupVex(files[0].className);

        for (bytes impIdx = 0u; impIdx < files[0].importCount; impIdx++) {
            VexImport imp = files[0].imports[impIdx];
            string resolved = nullptr;
            bool found = false;
            if (!imp.isExtern && !VexFront_isBuiltinSkip(imp.className)) {
                found = VexFront_resolveImportPath(&arena, vname, &dirs, imp, &resolved);
                if (found) {
                    if (!VexFrontStrVec_contains(&worklist, resolved)) {
                        VexFrontStrVec_push(&arena, &worklist, resolved);
                    }
                } else {
                    vex_err_import_cannot_resolve_import(
                        vname, (u32) imp.line,
                        VexStr_fromParts(imp.path.data, (bytes) ((i32) imp.path.len)));
                    importsOk = false;
                }
            }
            VexFrontImport fi;
            memset(&fi, 0, sizeof(fi));
            fi.path = VexFront_heapDupVex(imp.path);
            fi.className = VexFront_heapDupVex(imp.className);
            fi.resolvedFile = VexFront_heapDupC(found && resolved ? resolved : "");
            fi.line = (uint32_t) imp.line;
            VexFrontImpVec_push(&impVec, fi);
        }

        for (bytes idx = 0u; idx < worklist.count; idx++) {
            string path = worklist.items[idx];
            bytes depLen = 0u;
            char *depSrc = VexFront_readFileArena(&arena, path, &depLen);
            if (!depSrc) {
                continue;
            }
            VexTokenList toks;
            if (!vex_lex_all(&arena, depSrc, depLen, path, &toks)) {
                continue;
            }
            VexFile depFile;
            if (!vex_parse_file(&arena, &toks, path, depSrc, &depFile)) {
                continue;
            }
            bytes parsedIdx = fileCount;
            if (!VexFront_appendFileSlot(&arena, &files, &fileCount, &fileCap, depFile)) {
                break;
            }
            for (bytes nIdx = 0u; nIdx < files[parsedIdx].nestedClassCount; nIdx++) {
                (discard) VexFront_appendFileSlot(&arena, &files, &fileCount, &fileCap,
                                                  files[parsedIdx].nestedClasses[nIdx]);
            }
            for (bytes impIdx = 0u; impIdx < files[parsedIdx].importCount; impIdx++) {
                VexImport imp = files[parsedIdx].imports[impIdx];
                if (imp.isExtern || VexFront_isBuiltinSkip(imp.className)) {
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
                if (VexFront_resolveImportPath(&arena, path, &dirs, imp, &resolved)) {
                    if (!VexFrontStrVec_contains(&worklist, resolved)) {
                        VexFrontStrVec_push(&arena, &worklist, resolved);
                    }
                }
            }
        }

        static readonly string preludeNames[] = {
            "Primitive", "AnnotationTarget", "AnnotationRetention", "AnnotationCategory", "Annotation",
            "Array", "Atomic", "Coexist", "Final", "Future", "Lazy", "Mail", "Maybe",
            "Paged", "Probable", "Reactive", "Secure", "Sync", "Transient", "Try", "Virtual",
            "Vec2", "Vec3", "Vec4", "Mat2", "Mat3", "Mat4", "Rect"
        };
        bytes preludeCount = sizeof(preludeNames) / sizeof(preludeNames[0]);
        string primDir = nullptr;
        for (bytes s = 0u; s < dirs.count && !primDir; s++) {
            string base = dirs.items[s];
            bytes blen = strlen(base);
            char *p0 = (char *) VexCompilerArena_alloc(&arena, blen + 40u);
            snprintf(p0, blen + 40u, "%s/library/core/primitive/Primitive.vex", base);
            if (VexFront_fileExists(p0)) {
                char *d0 = (char *) VexCompilerArena_alloc(&arena, blen + 26u);
                snprintf(d0, blen + 26u, "%s/library/core/primitive", base);
                primDir = d0;
                break;
            }
            char *p1 = (char *) VexCompilerArena_alloc(&arena, blen + 32u);
            snprintf(p1, blen + 32u, "%s/core/primitive/Primitive.vex", base);
            if (VexFront_fileExists(p1)) {
                char *d1 = (char *) VexCompilerArena_alloc(&arena, blen + 18u);
                snprintf(d1, blen + 18u, "%s/core/primitive", base);
                primDir = d1;
                break;
            }
            char *p2 = (char *) VexCompilerArena_alloc(&arena, blen + 28u);
            snprintf(p2, blen + 28u, "%s/primitive/Primitive.vex", base);
            if (VexFront_fileExists(p2)) {
                char *d2 = (char *) VexCompilerArena_alloc(&arena, blen + 14u);
                snprintf(d2, blen + 14u, "%s/primitive", base);
                primDir = d2;
                break;
            }
        }
        if (primDir) {
            bytes dlen = strlen(primDir);
            for (bytes pi = 0u; pi < preludeCount; pi++) {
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
                char *ppath = (char *) VexCompilerArena_alloc(&arena, plen);
                snprintf(ppath, plen, "%s/%s.vex", primDir, cname);
                if (!VexFront_fileExists(ppath)) {
                    continue;
                }
                bytes pSrcLen = 0u;
                char *pSrc = VexFront_readFileArena(&arena, ppath, &pSrcLen);
                if (!pSrc) {
                    continue;
                }
                VexTokenList toks;
                if (!vex_lex_all(&arena, pSrc, pSrcLen, ppath, &toks)) {
                    continue;
                }
                VexFile pFile;
                if (!vex_parse_file(&arena, &toks, ppath, pSrc, &pFile)) {
                    continue;
                }
                bytes parsedIdx = fileCount;
                if (!VexFront_appendFileSlot(&arena, &files, &fileCount, &fileCap, pFile)) {
                    break;
                }
                for (bytes nIdx = 0u; nIdx < files[parsedIdx].nestedClassCount; nIdx++) {
                    (discard) VexFront_appendFileSlot(&arena, &files, &fileCount, &fileCap,
                                                      files[parsedIdx].nestedClasses[nIdx]);
                }
            }
            bool errorLoaded = false;
            for (bytes k = 0u; k < fileCount; k++) {
                if (VexStr_equalsC(files[k].className, "Error")) {
                    errorLoaded = true;
                    break;
                }
            }
            if (!errorLoaded) {
                bytes eplen = dlen + 24u;
                char *epath = (char *) VexCompilerArena_alloc(&arena, eplen);
                snprintf(epath, eplen, "%s/../error/Error.vex", primDir);
                if (VexFront_fileExists(epath)) {
                    bytes eSrcLen = 0u;
                    char *eSrc = VexFront_readFileArena(&arena, epath, &eSrcLen);
                    if (eSrc) {
                        VexTokenList etoks;
                        VexFile eFile;
                        if (vex_lex_all(&arena, eSrc, eSrcLen, epath, &etoks) &&
                            vex_parse_file(&arena, &etoks, epath, eSrc, &eFile)) {
                            (discard) VexFront_appendFileSlot(&arena, &files, &fileCount, &fileCap, eFile);
                        }
                    }
                }
            }
        }

        for (bytes fi = 0u; fi < fileCount; fi++) {
            bool isPrim = (fi == 0u);
            VexFront_collectFileSymbols(&files[fi], isPrim, isPrim ? vname : files[fi].filename, &symVec);
        }

        if (importsOk) {
            VexOverseer overseer;
            memset(&overseer, 0, sizeof(overseer));
            bool ovOk = vex_overseer_run(&overseer, &arena, files, fileCount, false);
            if (ovOk) {
                VexMirProgram mir;
                memset(&mir, 0, sizeof(mir));
                bool docOk = vex_doctor_check(&overseer, &mir);
                bool chkOk = vex_check_program(&overseer, &arena, files, fileCount);
                (*out).checkOk = docOk && chkOk;
            }
            for (bytes ei = 0u; ei < overseer.exprMetaCount; ei++) {
                VexExprMeta em = overseer.exprMeta[ei];
                if (!em.expr || !em.type.isKnown || em.type.name.len == 0u) {
                    continue;
                }
                VexFrontExprInfo info;
                memset(&info, 0, sizeof(info));
                info.line = (uint32_t) (*em.expr).line;
                info.col = (uint32_t) (*em.expr).col;
                info.typeName = VexFront_heapDupVex(em.type.name);
                info.isSlice = em.type.isSlice;
                if (em.ownerClass) {
                    info.ownerClass = VexFront_heapDupVex((*em.ownerClass).className);
                    info.defFile = VexFront_heapDupC((*em.ownerClass).filename ? (*em.ownerClass).filename : "");
                } else {
                    info.ownerClass = VexFront_heapDupC("");
                    info.defFile = VexFront_heapDupC("");
                }
                if (em.calleeMethod) {
                    info.memberName = (*em.calleeMethod).isConstruct
                        ? VexFront_heapDupC("construct")
                        : VexFront_heapDupVex((*em.calleeMethod).name);
                    info.defLine = (uint32_t) (*em.calleeMethod).line;
                } else if (em.resolvedField) {
                    info.memberName = VexFront_heapDupVex((*em.resolvedField).name);
                    info.defLine = (uint32_t) (*em.resolvedField).line;
                } else {
                    info.memberName = VexFront_heapDupC("");
                    info.defLine = 0u;
                }
                VexFrontExprVec_push(&exprVec, info);
            }
        }
    } else {
        (*out).primaryClass = VexFront_heapDupC("");
    }

    (*out).diags = diagVec.items;
    (*out).diagCount = diagVec.count;
    (*out).symbols = symVec.items;
    (*out).symbolCount = symVec.count;
    (*out).imports = impVec.items;
    (*out).importCount = impVec.count;
    (*out).exprs = exprVec.items;
    (*out).exprCount = exprVec.count;

    vex_diag_set_sink(nullptr, nullptr);
    VexCompilerArena_destroy(&arena);
    return true;
}

void vex_front_analysis_free(VexFrontAnalysis *analysis)
{
    if (!analysis) {
        return;
    }
    free((*analysis).primaryClass);
    for (size_t i = 0u; i < (*analysis).diagCount; i++) {
        free((*analysis).diags[i].code);
        free((*analysis).diags[i].file);
        free((*analysis).diags[i].message);
    }
    free((*analysis).diags);
    for (size_t i = 0u; i < (*analysis).symbolCount; i++) {
        free((*analysis).symbols[i].name);
        free((*analysis).symbols[i].owner);
        free((*analysis).symbols[i].typeName);
        free((*analysis).symbols[i].signature);
        free((*analysis).symbols[i].doc);
        free((*analysis).symbols[i].file);
    }
    free((*analysis).symbols);
    for (size_t i = 0u; i < (*analysis).importCount; i++) {
        free((*analysis).imports[i].path);
        free((*analysis).imports[i].className);
        free((*analysis).imports[i].resolvedFile);
    }
    free((*analysis).imports);
    for (size_t i = 0u; i < (*analysis).exprCount; i++) {
        free((*analysis).exprs[i].typeName);
        free((*analysis).exprs[i].ownerClass);
        free((*analysis).exprs[i].memberName);
        free((*analysis).exprs[i].defFile);
    }
    free((*analysis).exprs);
    memset(analysis, 0, sizeof(*analysis));
}

void vex_front_free_bytes(uint8_t *bytes)
{
    free(bytes);
}
