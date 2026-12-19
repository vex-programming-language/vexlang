#ifndef VEX_FRONT_H
#define VEX_FRONT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/**
 * Symbol classification kinds exported by vex_front_analyze_source.
 */
typedef enum VexFrontSymKind {
    VEX_FSYM_CLASS       = 1,
    VEX_FSYM_FIELD       = 2,
    VEX_FSYM_METHOD      = 3,
    VEX_FSYM_CONSTRUCTOR = 4,
    VEX_FSYM_ENUM        = 5,
    VEX_FSYM_ENUM_MEMBER = 6,
    VEX_FSYM_MOD_VAR     = 7,
    VEX_FSYM_ANNOTATION  = 8,
    VEX_FSYM_PARAM       = 9,
    VEX_FSYM_LOCAL       = 10
} VexFrontSymKind;

/**
 * Single structured compiler diagnostic captured during frontend analysis.
 *
 * uint8_t severity - 0=error, 1=warning, 2=note, 3=hint
 * char *code       - diagnostic code string (e.g. "ERR-INDEX")
 * char *file       - source filename or path
 * uint32_t line    - 1-based line number (0 if file-level)
 * uint32_t col     - 1-based column number (0 if line-level)
 * char *message    - human-readable diagnostic message
 */
typedef struct VexFrontDiag {
    uint8_t  severity;
    char    *code;
    char    *file;
    uint32_t line;
    uint32_t col;
    char    *message;
} VexFrontDiag;

/**
 * Single declared symbol collected from the primary file and its resolved imports.
 *
 * uint8_t kind            - VexFrontSymKind value
 * char *name              - unqualified symbol name
 * char *owner             - enclosing class or enum name
 * char *typeName          - resolved field, variable, or return type
 * char *signature         - formatted declaration signature
 * char *doc               - Javadoc comment text if present
 * char *file              - declaring file path
 * uint32_t line           - 1-based declaration line
 * uint32_t scopeStartLine - 1-based enclosing method start line (for params/locals)
 * uint32_t scopeEndLine   - 1-based enclosing method end line (for params/locals)
 * bool isPrimaryFile      - true when declared in the analyzed root file
 * bool isStatic           - true for static methods without self
 * bool isPrivate          - true for #private members
 */
typedef struct VexFrontSymbol {
    uint8_t  kind;
    char    *name;
    char    *owner;
    char    *typeName;
    char    *signature;
    char    *doc;
    char    *file;
    uint32_t line;
    uint32_t scopeStartLine;
    uint32_t scopeEndLine;
    bool     isPrimaryFile;
    bool     isStatic;
    bool     isPrivate;
} VexFrontSymbol;

/**
 * Resolved import entry for go-to-definition on #import lines.
 *
 * char *path         - dotted import path (e.g. "core.io.FileWatcher")
 * char *className    - imported class name
 * char *resolvedFile - resolved filesystem path (empty if unresolved)
 * uint32_t line      - 1-based import directive line
 */
typedef struct VexFrontImport {
    char    *path;
    char    *className;
    char    *resolvedFile;
    uint32_t line;
} VexFrontImport;

/**
 * Resolved expression type and definition target from Overseer metadata.
 *
 * uint32_t line    - 1-based expression line
 * uint32_t col     - 1-based expression column
 * char *typeName   - resolved type name
 * bool isSlice     - true when the resolved type is a slice
 * char *ownerClass - owning class name when resolved to a member/method
 * char *memberName - field or method name when resolved
 * char *defFile    - file path of target declaration
 * uint32_t defLine - 1-based declaration line of target
 */
typedef struct VexFrontExprInfo {
    uint32_t line;
    uint32_t col;
    char    *typeName;
    bool     isSlice;
    char    *ownerClass;
    char    *memberName;
    char    *defFile;
    uint32_t defLine;
} VexFrontExprInfo;

/**
 * Complete structured frontend analysis result for IDE and LSP consumers.
 *
 * bool parseOk                - true if lex and parse succeeded on the root file
 * bool checkOk                - true if overseer, doctor, and check all passed
 * char *primaryClass          - root class name (empty if parse failed)
 * VexFrontDiag *diags         - collected diagnostics array
 * size_t diagCount            - number of diagnostics
 * VexFrontSymbol *symbols     - collected symbols array
 * size_t symbolCount          - number of symbols
 * VexFrontImport *imports     - collected imports array
 * size_t importCount          - number of imports
 * VexFrontExprInfo *exprs     - resolved expression metadata for root file
 * size_t exprCount            - number of expression entries
 */
typedef struct VexFrontAnalysis {
    bool              parseOk;
    bool              checkOk;
    char             *primaryClass;
    VexFrontDiag     *diags;
    size_t            diagCount;
    VexFrontSymbol   *symbols;
    size_t            symbolCount;
    VexFrontImport   *imports;
    size_t            importCount;
    VexFrontExprInfo *exprs;
    size_t            exprCount;
} VexFrontAnalysis;

/**
 * Compiles Vex source text directly into an in-memory .vexc byte buffer.
 * @param src              UTF-8 / ASCII Vex source buffer
 * @param srcLen           byte length of src
 * @param virtualName      virtual filename used for diagnostics and import origin
 * @param stdlibDirs       optional array of stdlib root directories
 * @param stdlibDirCount   number of entries in stdlibDirs
 * @param allowGpuShellOut true to allow external GPU shader tools (glslangValidator)
 * @param outBytes         receives malloc-allocated .vexc bytes (free via vex_front_free_bytes)
 * @param outLen           receives serialized byte length
 * @param errBuf           optional output buffer receiving diagnostic error messages
 * @param errCap           byte capacity of errBuf
 * @return true on success, false on lex/parse/check/compaction error
 */
bool vex_front_compile_source(const char *src, size_t srcLen, const char *virtualName,
                              const char *const *stdlibDirs, size_t stdlibDirCount,
                              bool allowGpuShellOut,
                              uint8_t **outBytes, size_t *outLen,
                              char *errBuf, size_t errCap);

/**
 * Reads a Vex source file from disk and compiles it into an in-memory .vexc byte buffer.
 * @param path             filesystem path to the .vex source file
 * @param stdlibDirs       optional array of stdlib root directories
 * @param stdlibDirCount   number of entries in stdlibDirs
 * @param allowGpuShellOut true to allow external GPU shader tools (glslangValidator)
 * @param outBytes         receives malloc-allocated .vexc bytes (free via vex_front_free_bytes)
 * @param outLen           receives serialized byte length
 * @param errBuf           optional output buffer receiving diagnostic error messages
 * @param errCap           byte capacity of errBuf
 * @return true on success, false on I/O or compiler error
 */
bool vex_front_compile_file(const char *path,
                            const char *const *stdlibDirs, size_t stdlibDirCount,
                            bool allowGpuShellOut,
                            uint8_t **outBytes, size_t *outLen,
                            char *errBuf, size_t errCap);

/**
 * Runs lex, parse, import resolution, overseer, doctor, and type checker on source text
 * and populates structured diagnostics, symbols, imports, and expression metadata for LSP/IDE use.
 * @param src            UTF-8 / ASCII Vex source buffer
 * @param srcLen         byte length of src
 * @param virtualName    filesystem path or virtual filename for diagnostics and import resolution
 * @param stdlibDirs     optional array of stdlib root directories
 * @param stdlibDirCount number of entries in stdlibDirs
 * @param out            output analysis struct (caller frees with vex_front_analysis_free)
 * @return true when analysis ran (even if diagnostics were reported), false on invalid arguments
 */
bool vex_front_analyze_source(const char *src, size_t srcLen, const char *virtualName,
                              const char *const *stdlibDirs, size_t stdlibDirCount,
                              VexFrontAnalysis *out);

/**
 * Releases all heap memory owned by a VexFrontAnalysis result.
 * @param analysis analysis struct to destroy (may be nullptr)
 */
void vex_front_analysis_free(VexFrontAnalysis *analysis);

/**
 * Frees a byte buffer previously returned by vex_front_compile_source or vex_front_compile_file.
 * @param bytes buffer pointer (may be nullptr)
 */
void vex_front_free_bytes(uint8_t *bytes);

#endif
