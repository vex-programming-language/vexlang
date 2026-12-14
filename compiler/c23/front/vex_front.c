#include "vex_front.h"

#include "base/base.h"
#include "check/check.h"
#include "compactor/compactor.h"
#include "diag/diag.h"
#include "doctor/doctor.h"
#include "lex/lex.h"
#include "overseer/overseer.h"
#include "parse/parse.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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
           VexStr_equalsC(name, "System") ||
           VexStr_equalsC(name, "Range") ||
           VexStr_equalsC(name, "Annotation") ||
           VexStr_equalsC(name, "Object") ||
           VexStr_equalsC(name, "Enum") ||
           VexStr_equalsC(name, "ObjC");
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
            snprintf(cand, sizeof(cand), "%s/core/%s", stdlibDir, relPath + 4);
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
            snprintf(cand, sizeof(cand), "%s/%s", stdlibDir, relPath + 5);
            if (VexFront_fileExists(cand)) {
                *outPath = VexFront_dupStr(arena, cand);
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
            "Primitive", "AnnotationTarget", "AnnotationRetention", "Annotation",
            "Array", "Atomic", "Final", "Future", "Lazy", "Mail", "Maybe",
            "Parallel", "Probable", "Reactive", "Secure", "Sync", "Transient", "Virtual"
        };
        bytes preludeCount = sizeof(preludeNames) / sizeof(preludeNames[0]);
        string primDir = nullptr;
        for (bytes s = 0u; s < dirs.count && !primDir; s++) {
            string base = dirs.items[s];
            bytes blen = strlen(base);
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

void vex_front_free_bytes(uint8_t *bytes)
{
    free(bytes);
}
